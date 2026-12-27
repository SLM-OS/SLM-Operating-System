/*
 * task.c - Task management for SLM-OS
 */

#include "task.h"
#include "sched.h"
#include "pmm.h"
#include "uart.h"
#include "debug.h"
#include "smp.h"
#include "cpu_supervisor.h"
#include "spinlock.h"
#include "lockdep.h"
#include "arch.h"
#include "steal_trace.h"
#include "slot_trace.h"
#include "timer.h"
#include "steal_race.h"
#include "pi_mutex.h"
#include "ipc.h"
#include "race_points_s3.h"
#if !defined(PLATFORM_X86_64)
#include "vmm.h"
#include "elf.h"
#if !defined(PLATFORM_X86_64)
#include "cpu_security.h"
#endif
#endif
#ifdef CONFIG_AI_SCHEDULER
#include "sched_trace_ai.h"
#endif
#include "pd_witness.h"
#include "race_inject.h"
#include "pd_race_points.h"
#include <stddef.h>

/* Task table: cacheable BSS (task_table_init points task_table at it). */
static struct task *task_table;
static struct task task_table_fallback[MAX_TASKS];
static uint32_t next_task_id = 1;       /* ID 0 reserved for idle task */

/* Lock protecting task_table and next_task_id. */
static DEFINE_SPINLOCK(task_lock);
#define TASK_LOCK_IRQSAVE() \
    irq_flags_t _task_flags = spin_lock_irqsave(&task_lock)
#define TASK_UNLOCK_IRQRESTORE() \
    spin_unlock_irqrestore(&task_lock, _task_flags)

/* Per-CPU current running task (set by scheduler), in cacheable BSS.
 * Hardware coherency makes a CPU's write visible to other CPUs with no
 * cache maintenance (#1193). */
/* One cache line per CPU (cacheline.h, #1263): each CPU stores its own
 * element on every context switch and task_current() reads it on every
 * path, so packed elements made each switch on one CPU a cache miss in
 * task_current() on all the others. */
PERCPU_CELL_TYPE(percpu_task_slot_t, struct task *);
static percpu_task_slot_t current_task[MAX_CPUS];

void task_table_init(void)
{
    task_table = task_table_fallback;
    /* Once per slot, never again (#1147): a reused slot keeps a consistent
     * lock word even if a late task_kill still holds it. One class. */
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        spin_init_named(&task_table[i].wait_lock.lock, "task_wait_lock");
    }
}

/*
 * String copy helper (no libc)
 */
static void str_copy(char *dst, const char *src, size_t max)
{
    size_t i;
    for (i = 0; i < max - 1 && src[i] != '\0'; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

/*
 * Find a free slot in the task table.
 */
#if defined(CONFIG_SWO_DIAG)
/* #1512 diagnostics (task.h). */
static volatile uint32_t task_slot_diag_n;
static struct task_slot_diag_record task_slot_diag_log[TASK_SLOT_DIAG_LOG];

static void task_slot_diag_check(uint32_t kind, struct task *t)
{
    if (!task_sleep_queue_contains(t)) {
        return;
    }
    uint32_t n = __atomic_fetch_add(&task_slot_diag_n, 1, __ATOMIC_ACQ_REL);
    struct task_slot_diag_record *r = &task_slot_diag_log[n % TASK_SLOT_DIAG_LOG];
    __atomic_store_n(&r->seq, 0, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    r->kind = kind;
    r->slot = (uint32_t)(t - task_table);
    r->id = t->id;
    r->cpu = cpu_id();
    r->when = timer_get_count();
    size_t k = 0;
    for (; k + 1 < sizeof(r->name) && t->name[k]; k++) {
        r->name[k] = t->name[k];
    }
    r->name[k] = 0;
    __atomic_store_n(&r->seq, n + 1, __ATOMIC_RELEASE);
}

uint32_t task_slot_diag_count(void)
{
    return __atomic_load_n(&task_slot_diag_n, __ATOMIC_ACQUIRE);
}

bool task_slot_diag_get(uint32_t n, struct task_slot_diag_record *out)
{
    struct task_slot_diag_record *r = &task_slot_diag_log[n % TASK_SLOT_DIAG_LOG];
    if (__atomic_load_n(&r->seq, __ATOMIC_ACQUIRE) != n + 1) {
        return false;
    }
    *out = *r;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return __atomic_load_n(&r->seq, __ATOMIC_RELAXED) == n + 1;
}
#endif

static struct task *alloc_task_slot(void)
{
    for (int i = 0; i < MAX_TASKS; i++) {
        if (task_table[i].id == 0) {
            return &task_table[i];
        }
    }
    return NULL;
}

/* Forward declaration — defined in assembly (context.S for x86-64, inline below for ARM64) */
extern void task_entry_wrapper(void);

/*
 * Whether a task starting on `cpu` unmasks IRQs before running its
 * entry function (#1047). Tasks are created with DAIF.I=1 (see
 * task_create) so a timer IRQ can't land mid-context-restore, and
 * nothing else unmasks them: irq_restore / spin_unlock_irqrestore put
 * the saved, still-masked flags back, and only the idle loop ran
 * daifclr. Without this unmask a running task could never be
 * timer-preempted on Pi 5 or Jetson, and ticks landed only in idle.
 *
 * Mirrors the unmask rules in scheduler_start: every CPU when the
 * SECONDARY_PREEMPT trampoline is built (or on QEMU); on Pi 5 and
 * Jetson otherwise CPU 0 only, because without the trampoline a
 * secondary's timer ISR would call schedule() directly, which corrupts
 * the abandoned frame on real hardware. On those builds (e.g. Jetson
 * with JETSON_HW_TICK=OFF, or JETSON_HW_TICK=ON SECONDARY_PREEMPT=OFF)
 * secondaries get their ticks from COOP_PREEMPT. The default Pi 5 and
 * Jetson builds both set SECONDARY_PREEMPT (#777, #1050). x86-64 is
 * unchanged: its tasks are set up by its own context code.
 */
bool task_entry_unmasks_irq(uint32_t cpu)
{
#if defined(PLATFORM_X86_64)
    (void)cpu;
    return false;
#elif (defined(PLATFORM_RASPI5) || defined(PLATFORM_JETSON_ORIN_NANO)) && \
      !defined(SECONDARY_PREEMPT) && !defined(PI5_FIQ_TIMER)
    return cpu == 0;
#else
    (void)cpu;
    return true;
#endif
}

/*
 * C trampoline called from assembly task_entry_wrapper.
 * Callee-saved registers hold the entry point and argument; `prev` is the
 * task this CPU switched away from to start this one (switch_to's `old`,
 * NULL from scheduler_start), whose switch-out is completed here (#1213).
 */
void task_entry_trampoline(uint64_t entry_addr, uint64_t arg_addr,
                           struct task *prev)
{
    task_entry_t entry = (task_entry_t)entry_addr;
    void *arg = (void *)arg_addr;

    /* First thing on the new stack: the previous task's context is saved
     * and its stack is no longer in use (#1213). */
    sched_finish_switch(prev);

    /* Clear preempt_disabled for this CPU.
     * scheduler_start() sets it to 1 before switch_to(NULL, first),
     * but switch_to never returns — it jumps here.
     *
     * Then unmask IRQs (#1047): the context is fully restored, so the
     * mid-restore hazard that task_create's DAIF.I=1 guards against is
     * over. See task_entry_unmasks_irq for which CPUs. */
#if !defined(PLATFORM_X86_64)
    {
        uint64_t mpidr;
        __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
        /* cpu_logical_map[] lookup — Jetson dual-cluster safe (#647). */
        int hw_cpu = cpu_logical_id(mpidr);
        if (hw_cpu >= 0 && hw_cpu < (int)MAX_CPUS) {
            PD_WITNESS_FIRST_RUN();                 /* #1287 W1F */
            RACE_INJECT_POINT(RI_S1_FIRST_RUN);     /* #1284 forcing */
            PD_STORE(hw_cpu, 0, PDW_SITE_ENTRY_CLEAR);  /* #1287 W3 */
            PD_WITNESS_FIRST_EXIT();                /* #1287 W2F */
            SLOT_TRACE(ST_PD_CLEAR, task_current(), hw_cpu, hw_cpu, 1);
            steal_pdwin_clear((uint32_t)hw_cpu);    /* #1216 trace */
        }
        __asm__ volatile("dsb sy" ::: "memory");
        bool unmask = hw_cpu >= 0 && task_entry_unmasks_irq((uint32_t)hw_cpu);
        struct task *self = task_current();
        if (self) {
            /* The mask is the task's from here on: schedule() restores
             * its saved DAIF wherever it runs next (#1104). */
            self->entry_masked = unmask ? 0 : 1;
        }
        if (unmask) {
#if defined(PI5_FIQ_TIMER)
            __asm__ volatile("msr daifclr, #3" ::: "memory");  /* I+F */
#else
            __asm__ volatile("msr daifclr, #2" ::: "memory");  /* I */
#endif
            __asm__ volatile("isb" ::: "memory");
        }
    }
#else
    {
        PD_WITNESS_FIRST_RUN();                     /* #1287 W1F */
        PD_STORE(cpu_id(), 0, PDW_SITE_ENTRY_CLEAR);    /* #1287 W3 */
        PD_WITNESS_FIRST_EXIT();                    /* #1287 W2F */
        steal_pdwin_clear(cpu_id());                /* #1216 trace */
        __asm__ volatile("mfence" ::: "memory");
    }
#endif

#if !defined(PLATFORM_X86_64)
    SLOT_TRACE_ONLY({
        uint64_t st_sp;
        __asm__ volatile("mov %0, sp" : "=r"(st_sp));
        struct task *st_t = task_current();
        SLOT_TRACE(ST_FIRST_RUN, st_t, st_sp, st_t ? st_t->context.sp : 0, 0);
    })
#endif
    entry(arg);
    task_exit();
}

#if !defined(PLATFORM_X86_64)
/*
 * ARM64 task entry wrapper (inline assembly).
 *
 * When switch_to restores a new task, x19 = entry, x20 = arg, and x0
 * still holds switch_to's `old` argument (the task being switched out).
 * Passes all three to task_entry_trampoline as function arguments.
 */
__asm__(
    ".global task_entry_wrapper\n"
    ".type task_entry_wrapper, %function\n"
    "task_entry_wrapper:\n"
    "    mov x2, x0\n"         /* prev: switch_to's x0 (old), untouched by its restore half */
    "    mov x0, x19\n"
    "    mov x1, x20\n"
    "    b task_entry_trampoline\n"
);
#endif /* !PLATFORM_X86_64 — x86-64 wrapper is in context.S */

/* The context of a task that starts at `entry`, on an empty stack, when it is
 * switched in for the first time. */
static void init_first_context(struct task *task, task_entry_t entry, void *arg)
{
    /* Zero out the context first */
    for (size_t i = 0; i < sizeof(task->context); i++) {
        ((uint8_t *)&task->context)[i] = 0;
    }

#if defined(PLATFORM_X86_64)
    /* SysV x86-64 requires RSP % 16 == 8 at function entry (the CALL
     * that got there pushed an 8-byte return address onto a 16-aligned
     * stack). switch_to reaches the first C frame (task_entry_trampoline,
     * via task_entry_wrapper's tail-jmp) without a CALL, so reserve the
     * return-address slot here. Entering with stack_top itself (16-
     * aligned) made every SSE spill (`movaps` to the stack) #GP (#237). */
    task->context.rsp = (uint64_t)task->stack_top - 8;
    task->context.rip = (uint64_t)task_entry_wrapper;
    task->context.rbp = 0;                              /* Frame pointer */
    task->context.rflags = 0;                           /* IF=0: interrupts disabled */
    task->context.rbx = (uint64_t)entry;                /* Entry function */
    task->context.r12 = (uint64_t)arg;                  /* Argument */

    /* FXSAVE area (D2 / P1-6). Zero the buffer so fxrstor on first
     * switch restores an all-zero XMM/x87 state. Set FCW to the
     * Intel i387 init value (0x037F) — round-to-nearest, unmasked
     * precision/underflow/overflow/zero-divide/invalid, 53-bit
     * precision. Per Intel SDM Vol. 1 §8.1.5, this matches the
     * hardware-init state after a hard reset. */
    for (size_t i = 0; i < sizeof(task->context.fxsave); i++) {
        task->context.fxsave[i] = 0;
    }
    task->context.fxsave[0] = 0x7F;                     /* FCW low  */
    task->context.fxsave[1] = 0x03;                     /* FCW high */
    task->context.fxsave[24] = 0x80;                    /* MXCSR = 0x1F80 */
    task->context.fxsave[25] = 0x1F;                    /* (SSE masks) */
#else
    task->context.sp = (uint64_t)task->stack_top;
    task->context.x30 = (uint64_t)task_entry_wrapper;  /* Return address */
    task->context.x29 = 0;                              /* Frame pointer */
    task->context.daif = 0x080;  /* IRQ masked (DAIF I-bit set). context.S
                                  * restores DAIF last, just before its ret, so
                                  * 0x080 keeps IRQs masked from there until
                                  * task_entry_trampoline has finished the
                                  * switch; it then unmasks (#1047; irq_restore
                                  * alone never would, it restores the masked
                                  * flags). */

    /* Store entry point and arg in callee-saved registers for wrapper */
    task->context.x19 = (uint64_t)entry;
    task->context.x20 = (uint64_t)arg;
    SLOT_TRACE(ST_CREATE_CTX_DONE, task, task->context.sp, task->context.x19,
               task->context.x30);
#endif /* PLATFORM_X86_64 */
}

void task_restart(struct task *task, task_entry_t entry)
{
    lockdep_task_free(task);
    task_canary_init(task);
    init_first_context(task, entry, NULL);
    task->next = NULL;
    task->entry_masked = 0;
    task->state = TASK_READY;
    __atomic_store_n(&task->on_cpu, 0, __ATOMIC_RELEASE);
}

/*
 * Create a new task with specified priority.
 */
struct task *task_create_with_priority(const char *name, task_entry_t entry,
                                       void *arg, uint8_t priority)
{
    struct task *task;
    uint32_t task_id;

    /* Clamp priority to valid range */
    if (priority > TASK_PRIORITY_MAX) {
        priority = TASK_PRIORITY_MAX;
    }

    /* Allocate stack first (outside lock - pmm has its own locking) */
    size_t stack_pages = STACK_SIZE / 4096;
    void *stack = pmm_alloc_pages(stack_pages);
    if (!stack) {
        ERROR("task_create: failed to allocate stack");
        return NULL;
    }

    /* Acquire lock to access task_table and next_task_id */
    TASK_LOCK_IRQSAVE();

    /* Find free task slot */
    task = alloc_task_slot();
    if (!task) {
        TASK_UNLOCK_IRQRESTORE();
        pmm_free_pages(stack, stack_pages);
        if (task_reclaim_orphan()) {
            return task_create_with_priority(name, entry, arg, priority);
        }
        ERROR("task_create: no free task slots");
        return NULL;
    }

    /* Reserve task ID atomically */
    task_id = next_task_id++;

    /* Mark slot as used immediately (id != 0 means in use) */
    task->id = task_id;
    /* Replace the previous occupant's TASK_TERMINATED in the same
     * task_lock section (#1213), so a stale destroyer that takes
     * task_lock after this cannot pass task_destroy's TERMINATED check
     * on the new task. on_cpu is already 0 (task_destroy waited). */
    task->state = TASK_READY;
    task->on_cpu = 0;

    TASK_UNLOCK_IRQRESTORE();

    SLOT_TRACE(ST_CREATE_ALLOC, task, stack, __builtin_return_address(0), 0);

    /* Initialize rest of task structure (slot is ours now) */
    str_copy(task->name, name ? name : "unnamed", TASK_NAME_LEN);
    task->state = TASK_READY;
    task->next = NULL;
    task->cpu_affinity = CPU_AFFINITY_ANY;  /* Can run on any CPU */
    task->assigned_cpu = 0;                  /* Default to CPU 0 */
    task->priority = priority;
    task->effective_priority = priority;
    task->pi_priority = 0;              /* slot may be reused */
    task->pi_mutexes_held = 0;
    task->wait_kind = TASK_WAIT_NONE;   /* slot may be reused (#1147) */
    task->wait_obj = NULL;
    task->in_transit = 0;
    task->slot_fate = TASK_SLOT_NORMAL;
#ifdef CONFIG_AI_SCHEDULER
    task->ai_priority = TASK_AI_PRIORITY_NONE;  /* slot may be reused */
#endif
    task->deadline_ns = 0;                   /* No deadline by default */
#if defined(CONFIG_SWO_DIAG)
    task_slot_diag_check(TASK_SLOT_DIAG_CREATE, task);   /* #1512 */
#endif
    task->wake_time_ns = 0;                  /* Not sleeping */
    task->sleep_next = NULL;
    task->switches = 0;

    /* Set up stack (grows downward on ARM64) */
    task->stack_base = stack;
    task->stack_top = (void *)((uintptr_t)stack + STACK_SIZE);

    /* Plant canary at stack bottom — diagnostic for #601 Bug B. */
    task_canary_init(task);

    init_first_context(task, entry, arg);

    /* No cleanup callback by default */
    task->cleanup = NULL;
    task->cleanup_arg = NULL;

    /* User-mode defaults — task_create_user overrides is_user +
     * user_entry; #697 PR-3 will populate user_l1_pa. Explicit init
     * guards against stale-slot reuse. */
    task->is_user = 0;
    task->entry_masked = 0;
    task->flags = 0;    /* slot may be reused: no stale WAKEUP_PENDING (#1104) */
    task->user_entry = NULL;
    task->user_l1_pa = 0;
    task->user_stack_top = 0;
    task->user_stack_phys = 0;
    task->user_va_next = 0;
    task->user_asid = 0;
    for (int i = 0; i < TASK_SYS_BUFS; i++) {
        task->sys_buf[i] = NULL;
        task->sys_buf_pages[i] = 0;
    }

    DEBUG_PRINT("Created task '%s' (id=%u, stack=%p-%p, priority=%u)",
                task->name, task->id, task->stack_base, task->stack_top,
                task->priority);

    return task;
}

/*
 * Create a new task with default priority.
 */
struct task *task_create(const char *name, task_entry_t entry, void *arg)
{
    return task_create_with_priority(name, entry, arg, TASK_PRIORITY_DEFAULT);
}

#if !defined(PLATFORM_X86_64)
/*
 * Assembly trampoline that transitions from EL1 to EL0 via ERET.
 * Defined in user_entry.S.
 */
extern void user_task_enter(void *entry, void *stack_top, void *arg);

/*
 * Kernel-mode wrapper for user tasks.
 *
 * When switch_to() restores this task for the first time, x19=entry, x20=arg.
 * task_entry_trampoline calls this function, which then ERETs into EL0.
 *
 * Note: this runs in the kernel with interrupts on, like any kernel task
 * (task_entry_trampoline unmasked them, #1047, unless the task runs masked by
 * design, task_entry_unmasks_irq). user_task_enter masks them while it sets
 * up ELR and SPSR (#1580); the SPSR it writes, EL0t with nothing masked,
 * opens them at EL0.
 */
static void user_task_wrapper(void *arg)
{
    struct task *t = task_current();
    if (!t || !t->user_entry || !t->user_stack_top) {
        task_exit();
        return;
    }

    /* ERET to EL0 — does not return. SP_EL0 = the per-task EL0 stack
     * top (mapped into the per-task L1 with VMM_FLAG_USER), NOT the
     * kernel stack at t->stack_top — EL0 cannot access kernel VAs. */
    user_task_enter((void *)(uintptr_t)t->user_entry,
                    (void *)(uintptr_t)t->user_stack_top,
                    arg);

    /* Should never reach here */
    task_exit();
}

/*
 * Create a new user-mode (EL0) task.
 *
 * The task starts in kernel mode (via task_entry_wrapper) then
 * transitions to EL0 via ERET. Syscalls (SVC #0) return to EL1.
 */
/* Linker-defined .text.user range (#697 PR-4). The section holds the
 * EL0-runnable code+rodata pages; task_create_user maps PA→user VA at
 * USER_TEXT_VA so the ERET target lands inside the user window. */
extern char __text_user_start[];
extern char __text_user_end[];

struct task *task_create_user(const char *name, task_entry_t user_entry,
                              void *arg, uint8_t priority)
{
    /* Allocate the per-task L1 page table BEFORE the task slot. If the
     * allocation fails we never publish a half-initialized task; if the
     * task allocation fails we tear the L1 back down on the same path.
     * vmm_create_user_l1 mirrors the boot L1's kernel entries (L1[0..255])
     * and zeros the user window (L1[256..511]); subsequent user mappings
     * land in this L1 without touching the kernel's. */
#if !defined(PLATFORM_X86_64)
    /* No user process on a system with a core whose CSV3 field is 0 or
     * that has no PAN (#1673, cpu_security.h). */
    if (!cpu_security_user_allowed()) {
        ERROR("task_create_user: refused, a CPU is not fit for user "
              "processes (cpu-security)");
        return NULL;
    }
#endif
    uint64_t user_l1_pa = 0;
    if (vmm_create_user_l1(&user_l1_pa) != 0) {
        ERROR("task_create_user: vmm_create_user_l1 failed");
        return NULL;
    }

    uint16_t user_asid = vmm_alloc_asid();
    if (!user_asid) {
        ERROR("task_create_user: ASID pool exhausted");
        vmm_destroy_user_l1(user_l1_pa);
        return NULL;
    }

    /* Map every 4 KB page of .text.user into the per-task L1 at
     * USER_TEXT_VA, RX user. Multiple user tasks share the same backing
     * pages (the section is read-only and execute-only at EL0), so no
     * copy is needed. */
    uintptr_t text_user_kva = (uintptr_t)__text_user_start;
    size_t text_user_bytes = (size_t)(__text_user_end - __text_user_start);
    if ((text_user_kva & (PAGE_SIZE - 1)) != 0 ||
        (text_user_bytes & (PAGE_SIZE - 1)) != 0 ||
        text_user_bytes == 0) {
        ERROR("task_create_user: .text.user is not page-aligned/sized "
              "(start=0x%lx, size=0x%zx)", text_user_kva, text_user_bytes);
        vmm_destroy_user_l1(user_l1_pa);
        vmm_free_asid(user_asid);
        return NULL;
    }
    for (size_t off = 0; off < text_user_bytes; off += PAGE_SIZE) {
        uint64_t pa = (uint64_t)text_user_kva + off;
        uint64_t va = USER_TEXT_VA + off;
        if (vmm_user_map_page(user_l1_pa, va, pa,
                              VMM_FLAGS_USER_CODE) != 0) {
            ERROR("task_create_user: failed to map .text.user page "
                  "VA=0x%lx PA=0x%lx", va, pa);
            vmm_destroy_user_l1(user_l1_pa);
            vmm_free_asid(user_asid);
            return NULL;
        }
    }

    /* Allocate a single 4 KB EL0 stack page from PMM and map it RW
     * user at USER_STACK_PAGE_VA. Per-task; not shared. The PMM_OWNED
     * flag tells vmm_destroy_user_l1 to free this leaf when the task
     * is destroyed — no explicit user_stack_phys tracking needed. */
    void *user_stack_page = pmm_alloc_pages(1);
    if (!user_stack_page) {
        ERROR("task_create_user: failed to allocate user stack page");
        vmm_destroy_user_l1(user_l1_pa);
        vmm_free_asid(user_asid);
        return NULL;
    }
    if (vmm_user_map_page(user_l1_pa, USER_STACK_PAGE_VA,
                          (uint64_t)(uintptr_t)user_stack_page,
                          VMM_FLAGS_USER_DATA | VMM_FLAG_PMM_OWNED) != 0) {
        ERROR("task_create_user: failed to map user stack page");
        pmm_free_pages(user_stack_page, 1);
        vmm_destroy_user_l1(user_l1_pa);
        vmm_free_asid(user_asid);
        return NULL;
    }

    /* Translate the linker-resolved kernel VA of `user_entry` to its
     * user VA inside the mapped .text.user window. Out-of-range entries
     * fall through unchanged — that supports unit tests that pass a
     * kernel-only stub (e.g. task_exit) and immediately TERMINATE the
     * task without ever ERETing to EL0. */
    uintptr_t entry_kva = (uintptr_t)user_entry;
    uint64_t entry_va;
    if (entry_kva >= text_user_kva && entry_kva < text_user_kva + text_user_bytes) {
        entry_va = USER_TEXT_VA + (entry_kva - text_user_kva);
    } else {
        entry_va = entry_kva;
    }

    /* Create the kernel-side task slot last. If alloc fails we tear
     * down everything we've built up to this point. */
    struct task *task = task_create_with_priority(name, user_task_wrapper,
                                                   arg, priority);
    if (!task) {
        pmm_free_pages(user_stack_page, 1);
        vmm_destroy_user_l1(user_l1_pa);
        vmm_free_asid(user_asid);
        return NULL;
    }

    /* Mark as user-mode and stash the per-task address-space state.
     * No scheduler hand-off has happened yet (caller is responsible
     * for `scheduler_add_task`), so these stores can't race with
     * schedule() picking the task. */
    task->is_user = 1;
    task->user_entry = (void (*)(void *))(uintptr_t)entry_va;
    task->user_l1_pa = user_l1_pa;
    task->user_stack_top = USER_STACK_TOP;
    task->user_stack_phys = (uint64_t)(uintptr_t)user_stack_page;
    task->user_va_next = USER_MMAP_VA_START;
    task->user_asid = user_asid;

    return task;
}

/*
 * Create a user-mode task from a static ARM64 ELF blob.
 *
 * Sibling of task_create_user. Differences:
 *   - text/rodata/data come from PT_LOAD segments mapped by
 *     elf_load_user (each page PMM_OWNED), not the linker's
 *     `.text.user` window.
 *   - the user stack lives at USER_ELF_STACK_PAGE_VA (just below
 *     the mmap window) so it cannot collide with multi-page ELF
 *     segments. user_stack_top mirrors that VA.
 *   - the entry point is whatever ELF e_entry pointed at, used as
 *     the ERET target directly (no kernel→user VA translation).
 */
struct task *task_create_user_elf(const char *name,
                                  const void *blob, size_t blob_len,
                                  uint8_t priority)
{
    if (!blob || blob_len == 0) {
        return NULL;
    }

#if !defined(PLATFORM_X86_64)
    if (!cpu_security_user_allowed()) {
        ERROR("task_create_user_elf: refused, a CPU is not fit for user "
              "processes (cpu-security)");
        return NULL;
    }
#endif
    uint64_t user_l1_pa = 0;
    if (vmm_create_user_l1(&user_l1_pa) != 0) {
        ERROR("task_create_user_elf: vmm_create_user_l1 failed");
        return NULL;
    }

    uint16_t user_asid = vmm_alloc_asid();
    if (!user_asid) {
        ERROR("task_create_user_elf: ASID pool exhausted");
        vmm_destroy_user_l1(user_l1_pa);
        return NULL;
    }

    uint64_t entry_va = 0;
    int rc = elf_load_user(blob, blob_len, user_l1_pa, &entry_va);
    if (rc != ELF_OK) {
        ERROR("task_create_user_elf: elf_load_user failed: %s",
              elf_strerror(rc));
        vmm_destroy_user_l1(user_l1_pa);
        vmm_free_asid(user_asid);
        return NULL;
    }

    /* Allocate the EL0 stack page and map it RW-user at the ELF
     * stack VA. PMM_OWNED so vmm_destroy_user_l1 reclaims it
     * alongside the ELF segments at task teardown. */
    void *user_stack_page = pmm_alloc_pages(1);
    if (!user_stack_page) {
        ERROR("task_create_user_elf: failed to allocate user stack page");
        vmm_destroy_user_l1(user_l1_pa);
        vmm_free_asid(user_asid);
        return NULL;
    }
    if (vmm_user_map_page(user_l1_pa, USER_ELF_STACK_PAGE_VA,
                          (uint64_t)(uintptr_t)user_stack_page,
                          VMM_FLAGS_USER_DATA | VMM_FLAG_PMM_OWNED) != 0) {
        ERROR("task_create_user_elf: failed to map user stack page");
        pmm_free_pages(user_stack_page, 1);
        vmm_destroy_user_l1(user_l1_pa);
        vmm_free_asid(user_asid);
        return NULL;
    }

    struct task *task = task_create_with_priority(name, user_task_wrapper,
                                                   NULL, priority);
    if (!task) {
        pmm_free_pages(user_stack_page, 1);
        vmm_destroy_user_l1(user_l1_pa);
        vmm_free_asid(user_asid);
        return NULL;
    }

    task->is_user = 1;
    task->user_entry = (void (*)(void *))(uintptr_t)entry_va;
    task->user_l1_pa = user_l1_pa;
    task->user_stack_top = USER_ELF_STACK_TOP;
    task->user_stack_phys = (uint64_t)(uintptr_t)user_stack_page;
    task->user_va_next = USER_MMAP_VA_START;
    task->user_asid = user_asid;

    return task;
}
#endif /* !PLATFORM_X86_64 */

/*
 * Terminate the current task.
 */
void task_exit(void)
{
    struct task *task = task_current();

    /* Only print from CPU 0 — secondary CPUs don't have a cross-CPU
     * UART lock, so printing from multiple CPUs causes garbled output
     * and potential hangs. */
    if (cpu_id() == 0) {
        INFO("Task '%s' (id=%u) exiting", task->name, task->id);
    }

    /* Mask IRQs to prevent a timer-driven schedule() from racing with
     * the state change below. Without this, the timer can fire between
     * setting TASK_TERMINATED and scheduler_terminate_task(), causing
     * schedule() to find a terminated task still in the run queue
     * (pick_next_task returns it, next == current → panic). */
#if defined(CONFIG_SWO_DIAG)
    task_slot_diag_check(TASK_SLOT_DIAG_EXIT, task);     /* #1512 */
#endif
    /* #1512: leave the sleep queue before the slot can be reused. Only a
     * task put there while running (the #1505 misread did that) gets here
     * linked; a sleeper leaves the queue before it runs again. A waker in
     * task_wake_sleepers() that already took this task off the queue is
     * not seen here; it wakes only a task BLOCKED in the sleep wait
     * (sleep_leave_wait_locked), so it leaves this one alone.
     * task_destroy() unlinks too, for a task that another CPU ended with
     * scheduler_terminate_task() while it was linked and running. */
    (void)task_sleep_unlink(task);
    lockdep_task_exit(task);        /* LOCKDEP: held-at-exit */
    arch_irq_disable();
    SWO_PHASE(cpu_id(), SWO_PH_EXIT, task->id);

#ifdef CONFIG_AI_SCHEDULER
    {
        extern void sched_ai_record_completion(struct task *task);
        sched_ai_record_completion(task);
    }
    /* Decision-trace completion record (#880, separate from the
     * sched_ai utilization counter above). No-op when the AI trace
     * is not active. */
    sched_trace_ai_record_completion(task);
#endif

    /* Atomically set TASK_TERMINATED and dequeue under rq_lock.
     * Without this, a scheduler on another CPU could observe the task
     * still in the queue after the state flip but before dequeue runs,
     * picking a terminated task and panicking. */
    SLOT_TRACE(ST_EXIT, task, 0, 0, 0);
    scheduler_terminate_task(task);
    SWO_PHASE(cpu_id(), SWO_PH_EXIT_SCHED, task->id);

    /* Context-switch away. schedule() -> spin_lock_irqsave saves our
     * masked DAIF state. The context switch to the next task restores
     * that task's DAIF. */
    schedule();

    /* Should never reach here */
    panic("task_exit: schedule returned!");
}

/*
 * Get the calling task.
 *
 * The two loads (this CPU's id, then current_task[id]) run with IRQs
 * masked (#1505). With IRQs on, a tick between them could preempt the
 * caller and a thief could steal it; it then resumed on another CPU with
 * the old CPU's id and read the task that CPU runs now. task_exit took
 * that task as itself, terminated it and then had schedule() return to the
 * real caller ("task_exit: schedule returned!"); pi_mutex recorded a CPU's
 * idle task as owner. The argument for the masked form:
 *   - With IRQs (and, under PI5_FIQ_TIMER, FIQs) masked no tick or IPI is
 *     taken, so the caller cannot be switched out: the CPU that loads
 *     current_task[cpu] is the CPU whose id was read (synchronous
 *     exceptions taken here do not schedule).
 *   - current_task[cpu] is stored only by that CPU (task_set_current from
 *     schedule() and scheduler_start), so plain program order on one CPU
 *     makes the load see the last store; no cross-CPU barrier is needed.
 *     It names the task running here, which is the caller, except inside
 *     schedule() between task_set_current(next) and switch_to, where the
 *     outgoing code reads `next` (preempt_disabled covers that window; this
 *     function does not change it).
 *   - After the restore the caller may migrate, but the pointer it got
 *     still names it: a task's identity does not move with its CPU.
 * The save/restore pair nests, so callers that already have IRQs masked
 * (schedule(), IRQ handlers, spinlock sections) keep them masked. Under
 * PI5_FIQ_TIMER the Pi 5 tick arrives as an FIQ and runs timer_handler()
 * -> scheduler_tick(), which can reschedule, so F is masked as well (DAIF
 * I+F: irq_save_tick() in spinlock.h, the helper schedule() uses too; that
 * branch is compile-checked only, never booted); irq_restore writes back the
 * whole saved DAIF.
 * Cost: one DAIF save, mask and restore per call (about 3.8 ns per switch on
 * Jetson when schedule() called it). schedule() and scheduler_tick() hold IRQs
 * masked with a known CPU id, so they read task_current_on_cpu() instead.
 * Nothing in here prints: task_current() is reachable under the GPU
 * dispatch lock (scripts/check-gpu-lock-print.py).
 * RI_S2_TASK_CURRENT (empty unless RACE_INJECT=ON) sits between the loads
 * so test_task_current_migration can hold the window open.
 * With RACE_INJECT=ON, S4's filtered point 500 runs ahead of the masked
 * loads (a caller held there and moved is what broke the unmasked read)
 * and a witness after them checks the result against a masked reread
 * (task.h, #1262).
 */
#if defined(CONFIG_RACE_INJECT)
/* S4 forcing and witness for #1262/#1505 (task.h). Nothing prints here:
 * task_current() is reachable under the GPU dispatch lock. */
static task_current_ri_filter_t volatile task_current_ri_filter;
static volatile uint32_t task_current_ri_misreads;
static volatile uint32_t task_current_ri_gap_moved;
static struct task_current_ri_record task_current_ri_log[TASK_CURRENT_RI_LOG];

void task_current_ri_set_filter(task_current_ri_filter_t f)
{
    __atomic_store_n(&task_current_ri_filter, f, __ATOMIC_RELEASE);
}

uint32_t task_current_ri_misread_count(void)
{
    return __atomic_load_n(&task_current_ri_misreads, __ATOMIC_ACQUIRE);
}

uint32_t task_current_ri_gap_moved_count(void)
{
    return __atomic_load_n(&task_current_ri_gap_moved, __ATOMIC_RELAXED);
}

static void ri_copy_name(char *dst, size_t n, const struct task *t)
{
    const char *nm = t ? t->name : "NULL";
    size_t k = 0;
    for (; k + 1 < n && nm[k]; k++) {
        dst[k] = nm[k];
    }
    dst[k] = 0;
}

/* Point 500: `c0` is the CPU number the caller sampled. The filter sees
 * current_task[c0] read without masking, so a caller moved since c0 was
 * sampled is filtered on that CPU's task instead: a delay can be missed
 * or land on another task. Test-only effect; the witness below does not
 * depend on it. */
static void task_current_ri_gap(uint32_t c0)
{
    task_current_ri_filter_t f =
        __atomic_load_n(&task_current_ri_filter, __ATOMIC_ACQUIRE);
    if (f && c0 < MAX_CPUS && f(current_task[c0].v)) {
        RACE_INJECT_POINT(RI_S4_TASK_CURRENT_GAP);
        if (cpu_id() != c0) {
            __atomic_fetch_add(&task_current_ri_gap_moved, 1, __ATOMIC_RELAXED);
        }
    }
}

/* Witness: `t` was loaded from current_task[read_cpu]. The masked reread
 * names the caller (the argument in the comment above task_current()). */
static void task_current_ri_check(struct task *t, uint32_t read_cpu, void *ret)
{
    irq_flags_t fl = irq_save_tick();
    uint32_t now = cpu_id();
    struct task *self = current_task[now].v;
    irq_restore(fl);
    if (t == self) {
        return;
    }
    uint32_t n = __atomic_fetch_add(&task_current_ri_misreads, 1, __ATOMIC_ACQ_REL);
    struct task_current_ri_record *r = &task_current_ri_log[n % TASK_CURRENT_RI_LOG];
    __atomic_store_n(&r->seq, 0, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    r->read_cpu = read_cpu;
    r->now_cpu = now;
    r->caller_id = self ? self->id : 0;
    r->got_id = t ? t->id : 0;
    r->caller_idle = self ? is_idle_task(self) : 0;
    r->got_idle = t ? is_idle_task(t) : 0;
    r->ret = (uintptr_t)ret;
    r->when = timer_get_count();
    ri_copy_name(r->caller_name, sizeof(r->caller_name), self);
    ri_copy_name(r->got_name, sizeof(r->got_name), t);
    __atomic_store_n(&r->seq, n + 1, __ATOMIC_RELEASE);
}

bool task_current_ri_record_get(uint32_t n, struct task_current_ri_record *out)
{
    struct task_current_ri_record *r = &task_current_ri_log[n % TASK_CURRENT_RI_LOG];
    if (__atomic_load_n(&r->seq, __ATOMIC_ACQUIRE) != n + 1) {
        return false;
    }
    *out = *r;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return __atomic_load_n(&r->seq, __ATOMIC_RELAXED) == n + 1;
}
#endif

struct task *task_current(void)
{
#if defined(CONFIG_RACE_INJECT)
    task_current_ri_gap(cpu_id());
#endif
    irq_flags_t flags = irq_save_tick();
    uint32_t cpu = cpu_id();
    RACE_INJECT_POINT(RI_S2_TASK_CURRENT);
    struct task *t = task_current_on_cpu(cpu);
    irq_restore(flags);
#if defined(CONFIG_RACE_INJECT)
    task_current_ri_check(t, cpu, __builtin_return_address(0));
#endif
    return t;
}

struct task *task_current_on_cpu(uint32_t cpu)
{
    if (cpu >= MAX_CPUS) {
        return NULL;
    }
    return current_task[cpu].v;
}

/*
 * Set current running task (called by scheduler).
 */
void task_set_current(struct task *task)
{
    uint32_t cpu = cpu_id();
    current_task[cpu].v = task;
}

void task_clear_current_on(uint32_t cpu)
{
    if (cpu < MAX_CPUS) {
        current_task[cpu].v = NULL;
    }
}

/*
 * Get task by ID.
 */
struct task *task_get(uint32_t id)
{
    for (int i = 0; i < MAX_TASKS; i++) {
        if (task_table[i].id == id) {
            return &task_table[i];
        }
    }
    return NULL;
}

/*
 * Get task by table slot index.
 */
struct task *task_slot(uint32_t idx)
{
    if (idx >= MAX_TASKS) {
        return NULL;
    }
    return &task_table[idx];
}

bool task_is_slot(const struct task *t)
{
    const uintptr_t offset = (uintptr_t)t - (uintptr_t)task_table;
    return offset < MAX_TASKS * sizeof(*t) && offset % sizeof(*t) == 0;
}

/*
 * Free a terminated task's resources.
 *
 * This function reclaims the task's stack memory and frees the task slot
 * for reuse. Must only be called after the task has been removed from
 * all run queues and is no longer running.
 */
/*
 * Wait until no CPU is running `task` or still switching out of it
 * (#1213). The CPU that ran the task clears on_cpu with a store-release
 * after switch_to has saved the task's context and left its stack
 * (sched_finish_switch). The load-acquire here orders every later access
 * by this CPU (the slot clear below, pmm_free_pages of the stack, and a
 * later task_create's writes to the same slot and pages) after that CPU's
 * context save and stack use. Bounded: a CPU that never switches out
 * (wedged, or a task force-terminated while still running) makes the
 * caller leak the slot instead of freeing a stack in use.
 * Returns true when on_cpu is 0.
 */
static bool task_wait_off_cpu(struct task *task)
{
    if (!__atomic_load_n(&task->on_cpu, __ATOMIC_ACQUIRE)) {
        return true;
    }
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (__atomic_load_n(&task->on_cpu, __ATOMIC_ACQUIRE)) {
        if (timer_get_count() - t0 > 2 * f) {
            return false;
        }
#if defined(PLATFORM_X86_64)
        __asm__ volatile("pause" ::: "memory");
#else
        __asm__ volatile("yield" ::: "memory");
#endif
    }
    return true;
}

static int task_destroy_impl(struct task *task, bool check_gen,
                             uint32_t generation)
{
    if (!task) {
        return 0;
    }

    /* Idle-task guard (#200/#606 investigation, 2026-05-02 / 03).
     * Refuse to destroy an idle task — destroying one would leave
     * the owning CPU with no fallback for `pick_next_task`, leading
     * to the `terminated/destroyed task selected as next` panic
     * seen on pre-PR-598 baseline runs. Uses the O(1) flag-bit
     * predicate `is_idle_task()` (Linux PF_IDLE pattern) — replaces
     * an earlier loop-over-cpu_rq pointer comparison. */
    if (is_idle_task(task)) {
        panic("task_destroy: refusing to destroy idle task "
              "(task='%s', cpu_affinity=%u)", task->name, task->cpu_affinity);
    }

    /* A task cannot reclaim the stack it is running on (#1213). */
    if (task == task_current()) {
        WARN("task_destroy: task '%s' (id=%u) is the caller; not destroyed",
             task->name, task->id);
        return 0;
    }

    /* The state load-acquire orders the on_cpu read after it: a task
     * reads TERMINATED only after the on_cpu = 1 of its switch-in (both
     * were written by the CPU running it, separated by rq_lock
     * release/acquire), so an on_cpu of 0 seen here is the switch-out's,
     * not the stale 0 from before the task ever ran. */
    if (__atomic_load_n(&task->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED &&
        !task_wait_off_cpu(task)) {
        WARN("task_destroy: task '%s' (id=%u) still on a CPU after 2 s; "
             "leaking the slot (#1213)", task->name, task->id);
        return 0;
    }

    TASK_LOCK_IRQSAVE();

    /* The run-queue zombie reaper passes the generation it recorded; a
     * different generation means the owner destroyed the task first and
     * the slot may already hold a new task (#1213). */
    if (check_gen && task->generation != generation) {
        TASK_UNLOCK_IRQRESTORE();
        return 0;
    }

    /* Verify task is terminated */
    if (task->state != TASK_TERMINATED) {
        if (cpu_id() == 0 && !check_gen) {
            WARN("task_destroy: task '%s' not terminated (state=%d)",
                 task->name, task->state);
        }
        TASK_UNLOCK_IRQRESTORE();
        return 0;
    }

    if (task->slot_fate == TASK_SLOT_LOST) {
        TASK_UNLOCK_IRQRESTORE();
        return 0;       /* said when the task ended */
    }

    /* #1512: scheduler_terminate_task() and task_kill() take a sleeper off
     * the sleep queue themselves (task_sleep_kill_detach, #1147), but a
     * task linked there while it ran (what the #1505 misread did) and ended
     * by another CPU is RUNNING to them and stays linked. Unlink it before
     * the slot is cleared, or the next task_create() of this slot leaves
     * the new task linked there. Taken
     * under task_lock, after the TERMINATED and generation checks, so the
     * task unlinked is this slot's terminated task and not a live
     * successor. Lock order task_lock -> sleep_queue_lock; nothing takes
     * task_lock under sleep_queue_lock. */
    (void)task_sleep_unlink(task);

    SLOT_TRACE(ST_DESTROY, task, __builtin_return_address(0), task->stack_base,
               task->context.sp);
    lockdep_task_free(task);        /* LOCKDEP: a destroyed task's held locks */

    /* Capture info before clearing */
    void *stack = task->stack_base;
    uint32_t task_id = task->id;
    char task_name[TASK_NAME_LEN];
    str_copy(task_name, task->name, TASK_NAME_LEN);
    task_cleanup_t cleanup = task->cleanup;
    void *cleanup_arg = task->cleanup_arg;
    uint64_t user_l1_pa = task->user_l1_pa;
    uint64_t user_stack_phys = task->user_stack_phys;
    uint16_t user_asid = task->user_asid;
    /* Buffers of a system call the task was stopped in (task.h, sys_buf). */
    void *sys_buf[TASK_SYS_BUFS];
    uint32_t sys_buf_pages[TASK_SYS_BUFS];
    for (int i = 0; i < TASK_SYS_BUFS; i++) {
        sys_buf[i] = task->sys_buf[i];
        sys_buf_pages[i] = task->sys_buf_pages[i];
        task->sys_buf[i] = NULL;
        task->sys_buf_pages[i] = 0;
    }

    /* Clear task slot (marks as free: id == 0) */
    task->id = 0;
    task->name[0] = '\0';
    task->stack_base = NULL;
    task->stack_top = NULL;
    task->cleanup = NULL;
    task->cleanup_arg = NULL;
    task->is_user = 0;
    task->entry_masked = 0;
    task->flags = 0;    /* slot may be reused: no stale WAKEUP_PENDING (#1104) */
    task->user_entry = NULL;
    task->user_l1_pa = 0;
    task->user_stack_top = 0;
    task->user_stack_phys = 0;
    task->user_va_next = 0;
    task->user_asid = 0;

    /* Bump the slot generation (#139) so any still-cached captures in
     * per-CPU steal deques from the previous life of this slot will
     * fail the validator when a thief tries to accept them. Wraps
     * naturally — collisions require 2^32 reuses of the same slot
     * between a push and a still-outstanding steal probe, which is
     * not reachable by a realistic workload.
     */
    task->generation++;
    SLOT_TRACE(ST_DESTROY_DONE, task, task_id, 0, 0);

    TASK_UNLOCK_IRQRESTORE();

    /* Call cleanup callback first (e.g., to free ELF segment memory) */
    if (cleanup) {
        cleanup(cleanup_arg);
    }

    /* Free stack outside lock - pmm has its own locking */
    if (stack) {
        size_t stack_pages = STACK_SIZE / 4096;
        pmm_free_pages(stack, stack_pages);
    }
    for (int i = 0; i < TASK_SYS_BUFS; i++) {
        if (sys_buf[i]) {
            pmm_free_pages(sys_buf[i], sys_buf_pages[i]);
        }
    }

#if !defined(PLATFORM_X86_64)
    /* Free the per-task L1, all user-region L2/L3 sub-tables, and
     * any L3 leaf pages flagged VMM_FLAG_PMM_OWNED — that's the EL0
     * stack page allocated in task_create_user, plus any pages the
     * task mapped via mmap-style helpers. .text.user pages (kernel-
     * image PA, not PMM-owned) are left alone. */
    if (user_l1_pa) {
        vmm_destroy_user_l1(user_l1_pa);
    }
    /* Free the ASID after destroying the L1 — vmm_destroy_user_l1
     * doesn't touch TTBR0 (it just walks the L1 tree freeing pages),
     * so any other CPU that might still be running this task is the
     * scheduler's concern, not ours. The ASID-recycle TLB flush
     * happens at vmm_alloc_asid time when the slot is reused. */
    if (user_asid) {
        vmm_free_asid(user_asid);
    }
    (void)user_stack_phys;  /* now reclaimed by vmm_destroy_user_l1 */
#else
    (void)user_l1_pa;
    (void)user_stack_phys;
    (void)user_asid;
#endif

    /* Note: DEBUG_PRINT removed here to avoid output interleaving issues
     * during test runs with concurrent task destruction across multiple CPUs.
     * Task lifecycle is well-tested; enable if debugging task issues. */
    (void)task_name;
    (void)task_id;
    return 1;
}

void task_destroy(struct task *task)
{
    (void)task_destroy_impl(task, false, 0);
}

int task_destroy_gen(struct task *task, uint32_t generation)
{
    return task_destroy_impl(task, true, generation);
}

bool task_reclaim_orphan(void)
{
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *t = &task_table[i];
        /* First, so that a slot reused meanwhile is left alone. */
        const uint32_t generation = __atomic_load_n(&t->generation, __ATOMIC_ACQUIRE);
        if (t->id != 0 && task_is_over(t, generation) &&
            t->slot_fate == TASK_SLOT_ORPHAN && task_destroy_gen(t, generation)) {
            return true;
        }
    }
    return false;
}

/* ==========================================================================
 * Blocking waits and kill (#1147). The protocol is described at
 * struct task's wait_lock in task.h.
 * ========================================================================== */

irq_flags_t task_wait_lock_inspect(struct task *t)
{
    irq_flags_t flags = spin_lock_irqsave(&t->wait_lock.lock);
    /* The lock-word store must be visible before this CPU's later loads of
     * state / pi_mutexes_held: LDAXR/STXR alone let those loads be
     * satisfied early. This barrier and the one in task_wait_quiesce make
     * the store-buffering pair described at struct task's wait_lock. */
    smp_mb();
    return flags;
}

bool task_wait_lock_try_inspect(struct task *t, irq_flags_t *flags)
{
    const irq_flags_t f = irq_save();
    if (!spin_trylock(&t->wait_lock.lock)) {
        irq_restore(f);
        return false;
    }
    smp_mb();           /* as in task_wait_lock_inspect */
    *flags = f;
    return true;
}

void task_wait_unlock(struct task *t, irq_flags_t flags)
{
    spin_unlock_irqrestore(&t->wait_lock.lock, flags);
}

void task_wait_quiesce(struct task *t)
{
    /* Order the caller's store (READY, or a mutex count) before the load of
     * the lock word: the other half of the pair in task_wait_lock_inspect.
     * If the word reads free, any inspector that takes the lock later sees
     * the store; if held, wait for the release (acquire load), which makes
     * the inspector's writes (a placement hint, TERMINATED) visible here.
     * Each hold is short: every holder runs with IRQs masked and only
     * trylocks W-type locks or takes rq_lock / steal_deque_lock, which no
     * waker holds here (lock order W -> wait_lock -> rq_lock). The wait as
     * a whole is not fair: an inspector that retries could relock at once.
     * The retrying inspectors back off between attempts
     * (task_inspect_backoff) and stop at their own limit, which is what
     * bounds this loop. Pre-MMU the word stays 0. */
    smp_mb();
    while (__atomic_load_n(&t->wait_lock.lock.lock, __ATOMIC_ACQUIRE) != 0) {
#if defined(PLATFORM_X86_64)
        __asm__ volatile("pause" ::: "memory");
#else
        __asm__ volatile("yield" ::: "memory");
#endif
    }
}

void task_inspect_backoff(uint32_t *delay)
{
    uint32_t n = *delay;
    if (n < TASK_INSPECT_BACKOFF_MIN) {
        n = TASK_INSPECT_BACKOFF_MIN;
    }
    for (uint32_t i = 0; i < n; i++) {
#if defined(PLATFORM_X86_64)
        __asm__ volatile("pause" ::: "memory");
#else
        __asm__ volatile("yield" ::: "memory");
#endif
    }
    *delay = n < TASK_INSPECT_BACKOFF_MAX / 2u ? n * 2u : TASK_INSPECT_BACKOFF_MAX;
}

bool task_block_begin(struct task *self, uint8_t kind, void *obj)
{
    /* wait_kind / wait_obj first: the release of the compare-and-swap below
     * publishes them to an inspector that reads BLOCKED with acquire. */
    self->wait_kind = kind;
    self->wait_obj = obj;
    /* A kill that marked this task TERMINATED while it ran is final: the
     * task must not link itself into a wait, where a later wake would make
     * the reclaimed slot READY again (#1147), and must not overwrite the
     * TERMINATED with BLOCKED, which made task_destroy refuse the slot and
     * the kill silently fail. The compare-and-swap fails if a kill's
     * TERMINATED (itself a compare-and-swap from RUNNING, or a store with
     * the task off every CPU) landed first; if it succeeds, the kill's own
     * compare-and-swap from RUNNING fails and it retries, now seeing
     * BLOCKED. No lock is taken here (struct task's wait_lock). */
    task_state_t st = __atomic_load_n(&self->state, __ATOMIC_RELAXED);
    do {
        if (st == TASK_TERMINATED) {
            return false;
        }
    } while (!__atomic_compare_exchange_n(&self->state, &st, TASK_BLOCKED,
                                          false, __ATOMIC_RELEASE,
                                          __ATOMIC_RELAXED));
    return true;
}

void task_wake_locked(struct task *t)
{
    /* In the waker's hands until its scheduler_wake_task* (which clears it):
     * set before READY is published, so a terminate that reads READY sees it
     * and waits for the enqueue instead of marking TERMINATED a task the
     * waker is about to link (struct task's in_transit). */
    t->in_transit = 1;
    __atomic_store_n(&t->state, TASK_READY, __ATOMIC_RELEASE);
    /* An inspector that read BLOCKED before this store is still using
     * wait_kind / wait_obj (and may trylock the wait's lock, which the
     * caller holds, or write assigned_cpu): wait for it before clearing
     * them, before the caller releases the wait's lock and before the task
     * is queued (struct task's wait_lock). */
    task_wait_quiesce(t);
    t->wait_kind = TASK_WAIT_NONE;
    t->wait_obj = NULL;
}

void task_die_killed(void)
{
    LOCKDEP_MIGHT_SLEEP("task_die_killed");
    schedule();
    panic("task_die_killed: a killed task was scheduled again");
}

int task_detach_wait_locked(struct task *t)
{
    switch (t->wait_kind) {
    case TASK_WAIT_PI_MUTEX:
        return pi_mutex_kill_detach(t);
    case TASK_WAIT_SLEEP:
        return task_sleep_kill_detach(t);
    case TASK_WAIT_MSGQ_SEND:
    case TASK_WAIT_MSGQ_RECV:
        return msg_queue_kill_detach(t);
    default:
        /* BLOCKED is entered only through task_block_begin, which sets a
         * kind; a BLOCKED task without one is a bug elsewhere. */
        return TASK_DETACH_INCONSISTENT;
    }
}

/*
 * A killed task whose CPU has died leaves it when the CPU supervisor settles
 * that CPU (#1883). The supervisor is a task on CPU 0, perhaps this one, so
 * sleep until then instead of spinning in task_destroy.
 */
#define KILL_DEAD_CPU_WAIT_MS   5000u

static void wait_for_dead_cpu(const struct task *t, uint32_t generation)
{
    const uint64_t t0 = timer_get_count();
    const uint64_t limit = timer_get_frequency() / 1000u * KILL_DEAD_CPU_WAIT_MS;
    while (cpu_supervisor_is_running() && !task_is_over(t, generation) &&
           timer_get_count() - t0 < limit) {
        const uint32_t on = __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE);
        if (on == 0 || cpu_is_online(on - 1u)) {
            return;
        }
        sleep_ms(10);
    }
}

int task_kill(struct task *t, uint32_t generation)
{
    if (!t || t == task_current() || is_idle_task(t)) {
        return TASK_KILL_REFUSED;
    }

    /* Transient states end within a scheduling cycle: a READY task between
     * another CPU's dequeue and enqueue (steal, rebalance, migrate, a wake
     * between task_wake_locked and its scheduler_add_task), or a wait lock
     * held by its owner. Retry for up to 1 s. */
    uint64_t t0 = timer_get_count();
    uint64_t limit = timer_get_frequency();
    uint32_t backoff = TASK_INSPECT_BACKOFF_MIN;
    for (uint32_t attempt = 0;; attempt++) {
        irq_flags_t flags;
        if (!task_wait_lock_try_inspect(t, &flags)) {
            /* Another inspector, or one that died with its CPU. */
            if (task_is_over(t, generation)) {
                return t->generation == generation ? TASK_KILL_ALREADY : TASK_KILL_GONE;
            }
            if (timer_get_count() - t0 > limit) {
                WARN("task_kill: task '%s' (id=%u): its wait lock was held for "
                     "1 s", t->name, t->id);
                return TASK_KILL_BUSY;
            }
            task_inspect_backoff(&backoff);
            continue;
        }
        if (t->generation != generation || t->id == 0) {
            task_wait_unlock(t, flags);
            return TASK_KILL_GONE;
        }
        task_state_t st = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
        if (st == TASK_TERMINATED || st == TASK_DESTROYED) {
            task_wait_unlock(t, flags);
            if (t->slot_fate == TASK_SLOT_ORPHAN && task_is_over(t, generation)) {
                (void)task_destroy_gen(t, generation);
            }
            return TASK_KILL_ALREADY;
        }
        /* Exact for the whole decision: a task adds to its count and then
         * waits out this lock before it re-checks for TERMINATED
         * (pi_mutex.c, task_wait_quiesce), so either this read sees the
         * count or the task sees the TERMINATED stored below. */
        if (__atomic_load_n(&t->pi_mutexes_held, __ATOMIC_RELAXED) != 0) {
            task_wait_unlock(t, flags);
            return TASK_KILL_HOLDS_LOCK;
        }
        /* Test hook: a waker, blocker or locker racing this decision. */
        RACE_INJECT_POINT(RI_S3_KILL_DECIDE);
        bool done;
        int detach = TASK_DETACH_DONE;
        uint8_t kind = t->wait_kind;
        if (st == TASK_BLOCKED) {
            detach = task_detach_wait_locked(t);
            done = detach == TASK_DETACH_DONE;
        } else {
            done = scheduler_kill_task(t) == 0;
        }
        task_wait_unlock(t, flags);
        if (done) {
            break;
        }
        if (detach == TASK_DETACH_INCONSISTENT) {
            /* Printed once, with no lock held. Not retried: the state does
             * not fix itself. */
            WARN("task_kill: task '%s' (id=%u) BLOCKED but not linked in its "
                 "wait (kind %u)", t->name, t->id, (unsigned)kind);
            return TASK_KILL_INCONSISTENT;
        }
        if (timer_get_count() - t0 > limit) {
            WARN("task_kill: task '%s' (id=%u) did not settle in 1 s (state=%d)",
                 t->name, t->id, (int)t->state);
            return TASK_KILL_BUSY;
        }
        /* Give a waker polling wait_lock (task_wait_quiesce) the word for
         * a growing interval before relocking. */
        task_inspect_backoff(&backoff);
        if ((attempt & 15u) == 15u) {
            yield();
        }
    }

    /* TERMINATED and on no queue or wait. task_destroy_gen waits for it to
     * leave its CPU; if the run-queue zombie reaper got there first the
     * generation moved on, which also means the slot was reclaimed. */
    wait_for_dead_cpu(t, generation);
    if (!task_destroy_gen(t, generation) && t->generation == generation) {
        /* Its CPU may have been printing the fault dump until just now. */
        wait_for_dead_cpu(t, generation);
        if (task_is_over(t, generation)) {
            (void)task_destroy_gen(t, generation);
        }
    }
    return t->generation != generation ? TASK_KILL_OK : TASK_KILL_LEAKED;
}

/*
 * Set task CPU affinity.
 */
void task_set_affinity(struct task *task, uint32_t cpu)
{
    if (!task) return;

    task->cpu_affinity = cpu;

    /* If pinning a task that is not queued yet, place it there too. Never
     * for the caller itself: a running task's assigned_cpu names its CPU
     * (see task.h; written by the enqueue that put it on that CPU). */
    if (cpu != CPU_AFFINITY_ANY && cpu < cpu_count && task != task_current()) {
        task->assigned_cpu = cpu;
    }
}

/*
 * Get task CPU affinity.
 */
uint32_t task_get_affinity(struct task *task)
{
    if (!task) return CPU_AFFINITY_ANY;
    return task->cpu_affinity;
}

/*
 * Set task priority.
 */
void task_set_priority(struct task *task, uint8_t priority)
{
    if (!task) return;

    /* Clamp to valid range */
    if (priority > TASK_PRIORITY_MAX) {
        priority = TASK_PRIORITY_MAX;
    }

    task->priority = priority;
#ifdef CONFIG_AI_SCHEDULER
    /* An explicit priority overrides the last AI decision (#1069). */
    task->ai_priority = TASK_AI_PRIORITY_NONE;
#endif

    /* Update effective priority (may be boosted by deadline) */
    if (task->effective_priority < priority) {
        task->effective_priority = priority;
    }
}

/*
 * Get task priority.
 */
uint8_t task_get_priority(struct task *task)
{
    if (!task) return TASK_PRIORITY_NORMAL;
    return task->priority;
}

/*
 * Get effective task priority (includes deadline boost).
 */
uint8_t task_get_effective_priority(struct task *task)
{
    if (!task) return TASK_PRIORITY_NORMAL;
    return task->effective_priority;
}

/*
 * Set task deadline.
 */
void task_set_deadline(struct task *task, uint64_t deadline_ns)
{
    if (!task) return;
    task->deadline_ns = deadline_ns;
}

/*
 * Get task deadline.
 */
uint64_t task_get_deadline(struct task *task)
{
    if (!task) return 0;
    return task->deadline_ns;
}

/*
 * Set task cleanup callback.
 */
void task_set_cleanup(struct task *task, task_cleanup_t cleanup, void *cleanup_arg)
{
    if (!task) return;
    task->cleanup = cleanup;
    task->cleanup_arg = cleanup_arg;
}

/* ========================================================================
 * Stack canary diagnostic — #601 Bug B investigation
 * ====================================================================== */

void task_canary_init(struct task *task)
{
    if (!task || !task->stack_base) return;
    uint64_t *p = (uint64_t *)task->stack_base;
    const uint32_t n = TASK_STACK_CANARY_BYTES / sizeof(uint64_t);
    for (uint32_t i = 0; i < n; i++) {
        p[i] = TASK_STACK_CANARY_PATTERN;
    }
}

static int task_canary_check_impl(struct task *task, bool unlocked)
{
    if (!task || !task->stack_base || task->id == 0) return 0;
    const uint64_t *p = (const uint64_t *)task->stack_base;
    const uint32_t n = TASK_STACK_CANARY_BYTES / sizeof(uint64_t);
    int broken = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (p[i] == TASK_STACK_CANARY_PATTERN) continue;
        broken = 1;
        /* Log offset + actual value + ASCII interpretation. */
        uint64_t v = p[i];
        char ascii[9];
        for (int j = 0; j < 8; j++) {
            uint8_t b = (uint8_t)(v >> (j * 8));
            ascii[j] = (b >= 0x20 && b < 0x7F) ? (char)b : '.';
        }
        ascii[8] = '\0';
        if (unlocked) {
            uart_printf_unlocked(
                "[canary] BROKEN task='%s' id=%u stack_base=%p "
                "+0x%lx: 0x%lx  \"%s\"\n",
                task->name, task->id, task->stack_base,
                (unsigned long)(i * sizeof(uint64_t)),
                (unsigned long)v, ascii);
        } else {
            uart_printf("[canary] BROKEN task='%s' id=%u stack_base=%p "
                        "+0x%lx: 0x%lx  \"%s\"\n",
                        task->name, task->id, task->stack_base,
                        (unsigned long)(i * sizeof(uint64_t)),
                        (unsigned long)v, ascii);
        }
    }
    return broken;
}

int task_canary_check(struct task *task)
{
    return task_canary_check_impl(task, false);
}

/* Shared implementation. `unlocked` selects between the locked
 * uart_printf path (safe from normal task context) and the
 * uart_printf_unlocked path (safe from panic context where the
 * UART lock cannot be held). See task.h for the public callers. */
static int task_canary_check_all_impl(bool unlocked)
{
    int broken_count = 0;
    /* Iterate without taking the task_lock — this is observation only,
     * a torn read of `id` just means we miss a transient zero or new
     * task, which is acceptable for diagnostic purposes. */
    if (unlocked) {
        uart_printf_unlocked("[canary] Task stack inventory:\n");
    } else {
        uart_printf("[canary] Task stack inventory:\n");
    }
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *t = &task_table[i];
        if (t->id == 0) continue;
        if (!t->stack_base) continue;
        if (unlocked) {
            uart_printf_unlocked("  id=%u name='%s' stack=[%p..%p)\n",
                                 t->id, t->name, t->stack_base, t->stack_top);
        } else {
            uart_printf("  id=%u name='%s' stack=[%p..%p)\n",
                        t->id, t->name, t->stack_base, t->stack_top);
        }
        if (task_canary_check_impl(t, unlocked)) {
            broken_count++;
        }
    }
    return broken_count;
}

int task_canary_check_all(void)
{
    return task_canary_check_all_impl(false);
}

int task_canary_check_all_unlocked(void)
{
    return task_canary_check_all_impl(true);
}

#if defined(ENABLE_BOOT_TESTS)
const volatile void *task_current_slot_addr(uint32_t cpu)
{
    if (cpu >= MAX_CPUS) {
        return NULL;
    }
    return (const volatile void *)&current_task[cpu].v;
}
#endif
