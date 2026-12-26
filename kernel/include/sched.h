/*
 * sched.h - Scheduler for SLM-OS
 *
 * Per-core priority scheduler with preemptive timer support.
 * Each CPU has its own run queue with a per-queue lock to reduce contention.
 * Cross-queue operations (migration) lock both queues in CPU ID order.
 */

#ifndef SCHED_H
#define SCHED_H

#include "task.h"
#include "smp.h"
#include "config.h"
#include "cacheline.h"
#include "sched_diag.h"     /* sched_diag[] externs, matched to sched.c (#1193) */

/*
 * Per-CPU run queue.
 *
 * The queues are cacheable BSS; the lock is a separate cacheable array
 * (rq_lock[] in sched.c), not a field.
 *
 * Exposed in the header so scheduling policies can inspect queue state
 * (e.g., ready_count, head) for CPU assignment decisions. Policies must
 * NOT modify run queue fields — use scheduler_add_task_to_cpu() etc.
 */
struct cpu_runqueue {
    struct task *head;
    struct task *tail;
    struct task *idle_task;
    struct task *zombie;
    uint32_t zombie_gen;        /* zombie->generation when it was recorded (#1213) */
    uint32_t ready_count;
    /* enum rq_closed (sched.c). Nonzero: nobody may use this queue any more.
     * Its CPU stopped and either took its lock with it or stays off for the
     * rest of the boot. Every path that takes another CPU's rq_lock then fails
     * instead of spinning (rq_lock_remote in sched.c). */
    uint32_t closed;
#ifdef CONFIG_AI_SCHEDULER
    uint64_t running_ticks;     /* Ticks where current task is not idle */
    uint64_t total_ticks;       /* Total ticks since boot on this CPU */
#endif
} CACHE_LINE_ALIGNED;
CACHE_LINE_ASSERT_PADDED(struct cpu_runqueue);

/*
 * preempt_disabled[cpu].v: set while `cpu` is inside its context-switch
 * window (definition and history in sched.c). One cache line per CPU
 * (cacheline.h, #1263). This is the only declaration: a local extern with
 * the old `volatile int []` type would index with the wrong stride.
 */
extern percpu_int_t preempt_disabled[MAX_CPUS];

/*
 * Get the run queue for a CPU. Used by scheduling policies to inspect
 * queue state. Policies must not modify the returned struct.
 */
struct cpu_runqueue *sched_cpu_rq(uint32_t cpu);

/*
 * What the death of a CPU means for its tasks. The caller is the CPU
 * supervisor (kernel/sched/cpu_supervisor.c): PSCI says that `cpu` is off, or
 * it was started again and still waits in secondary_init(). IRQs masked, one
 * caller at a time, no lock held.
 *
 * sched_dead_cpu_ok(): whether the CPU may be started again. It may not if it
 * stopped while it held its own run-queue lock or steal-deque lock, or the
 * wait_lock of a task it was in. The locks are tried for RQ_DEAD_LOCK_MS,
 * never broken: what they protect may be half changed. Changes nothing else.
 * Must come before sched_settle_dead_cpu(), which uses what it found.
 *
 * sched_settle_dead_cpu(): the one place that decides (#1733).
 *  - The task the CPU was running can never continue: its registers are gone.
 *    It is TERMINATED and off its CPU (task_is_over), as are one that the CPU
 *    was just switching out and one it was just switching in. task->on_cpu
 *    names them.
 *  - Tasks waiting on the CPU's queue were not running, so they are intact.
 *    An unpinned one moves to a CPU that runs. A pinned one stays queued if
 *    `restart`, for the CPU to run it; otherwise it can never run again and is
 *    TERMINATED. One that the CPU was stealing is on no queue and moves too.
 *  - Without `restart` the queue is closed: later wakes of tasks pinned to the
 *    CPU end them (scheduler_wake_task), and nobody takes its lock again.
 * Every task it touched is listed in `out` for the caller to print.
 *
 * sched_reap_exited(): frees the slot of a task that had exited on the CPU and
 * waited there for its reaper. Interrupts as for task_destroy(): not masked, no
 * lock held. The slots of the tasks that were ended stay for their owners
 * (enum task_slot_fate).
 *
 * sched_cpu_not_dead(): takes back what sched_dead_cpu_ok() did, for a CPU that
 * turned out to be on.
 */
enum sched_dead_fate {
    SCHED_DEAD_RUNNING,         /* was running there: TERMINATED */
    SCHED_DEAD_MOVED,           /* was queued: moved to another CPU */
    SCHED_DEAD_KEPT,            /* was queued: waits for the restarted CPU */
    SCHED_DEAD_ENDED,           /* was queued, pinned: TERMINATED */
    SCHED_DEAD_STUCK,           /* could not be ended; left as it is */
};
struct sched_dead_list {
    uint32_t count;
    struct {
        uint32_t id;
        enum sched_dead_fate fate;
        char name[TASK_NAME_LEN];
        uint8_t mutexes;        /* pi_mutexes it held */
    } task[MAX_TASKS];
    struct task *exited;        /* the queue's zombie, or NULL */
    uint32_t exited_gen;
};
bool sched_dead_cpu_ok(uint32_t cpu);
void sched_settle_dead_cpu(uint32_t cpu, bool restart, struct sched_dead_list *out);
void sched_reap_exited(const struct sched_dead_list *dead);
void sched_cpu_not_dead(uint32_t cpu);

/*
 * Zero every field of a run queue, the AI tick counters included
 * (#1045). Scheduler-internal: scheduler_init calls it for each CPU
 * (the run queues once came from unzeroed NC memory that held Linux
 * data after a Jetson kexec). Exposed only so tests can run it on a
 * poisoned queue. The byte-wise volatile stores date from that NC
 * placement, where no wide or DC ZVA store could be emitted.
 */
void sched_runqueue_clear(struct cpu_runqueue *rq);

/*
 * Initialize the scheduler (boot CPU).
 *
 * Sets up the idle task and prepares the run queue.
 * Must be called before any other scheduler functions.
 */
void scheduler_init(void);

/*
 * Initialize scheduler for a secondary CPU.
 *
 * Creates the idle task for this CPU, or, when the CPU was started before,
 * lets its idle task begin again. Called by secondary CPUs
 * during their initialization before calling scheduler_start().
 *
 * @cpu: The logical CPU ID of the calling CPU
 */
void scheduler_init_secondary(uint32_t cpu);

/*
 * Check if the scheduler has been initialized.
 *
 * Used by secondary CPUs to wait for CPU 0 to initialize the scheduler
 * before they attempt to start their own scheduling.
 *
 * Returns: true if scheduler_init() has completed, false otherwise
 */
int scheduler_is_initialized(void);

/*
 * Add a new task to a run queue: to the CPU it is pinned to, or to a running
 * CPU chosen by the policy.
 *
 * @task: Task to add (must be in READY state)
 *
 * Returns: 0 when queued, which an unpinned READY task always is. -1 as
 * scheduler_add_task_to_cpu, when the task is pinned to a CPU that is not
 * running. A woken task goes through scheduler_wake_task instead.
 */
int scheduler_add_task(struct task *task);

/*
 * Remove a task from the run queue.
 *
 * @task: Task to remove
 */
void scheduler_remove_task(struct task *task);

/*
 * Recompute task->effective_priority from its base, deadline and inherited
 * priority. Does not move the task; see sched_reposition_task.
 */
void sched_refresh_effective_priority(struct task *task);

/*
 * Move a queued task to the position its current priority calls for, keeping
 * its place if the queue order already holds. No-op for a task that is not in
 * its CPU's run queue. Takes rq_lock, so it must not be called with one held.
 */
void sched_reposition_task(struct task *task);

/* Test-only (#1241, #1147): CPU whose run queue holds the task, or -1; and
 * unlink a task from one CPU's queue. Built in every image, because the
 * test sources are linked into production kernels too. */
int sched_test_find_queued(const struct task *task);
int sched_test_find_queued_assigned(const struct task *task, uint32_t *assigned);
bool sched_test_dequeue(struct task *task, uint32_t cpu);
bool sched_test_dequeue_transit(struct task *task, uint32_t cpu);
void sched_test_enqueue(struct task *task, uint32_t cpu);
#if defined(ENABLE_BOOT_TESTS)
/* Take this CPU's run-queue lock, for a task that then turns the CPU off;
 * and make a retired CPU's queue usable again, its lock included. */
void sched_test_take_own_rq_lock(void);
void sched_test_reopen_dead_cpu(uint32_t cpu);
#endif

/*
 * task_kill's step for a READY or RUNNING task (#1147): marks it TERMINATED
 * and dequeues it under rq_lock[assigned_cpu]. Caller holds task->wait_lock.
 * Returns 0 when done, nonzero when the task is in a transient state (READY
 * between another CPU's dequeue and enqueue); the caller retries.
 */
int scheduler_kill_task(struct task *task);

/*
 * Mark a task TERMINATED and dequeue it atomically under rq_lock.
 * Used by task_exit to close the pick-a-terminated-task race:
 * without a single locked region around state=TERMINATED + dequeue,
 * a cross-CPU scheduler on Pi 5 could observe stale state and pick
 * the zombie.
 */
void scheduler_terminate_task(struct task *task);

/*
 * Select next task and perform context switch.
 *
 * Called by:
 *   - yield() for voluntary switch
 *   - Timer interrupt handler for preemptive switch
 */
void schedule(void);

/*
 * Voluntarily yield the CPU to another task.
 *
 * Current task goes to back of run queue.
 */
void yield(void);

/*
 * Start the scheduler on the specified CPU.
 *
 * Caller passes the logical CPU ID, so the function does not depend on
 * cpu_id() during bring-up. Enables timer,
 * unmasks interrupts, and switches to the first task. Does not return.
 */
void scheduler_start(uint32_t cpu);

#if defined(ENABLE_BOOT_TESTS)
/* Test kernels only (#1550): how each CPU entered the scheduler, indexed by
 * cpu_id() of the CPU that did it. Read by the AP tests in test_x86_boot.c. */
struct sched_start_probe {
    uint32_t arg1;              /* scheduler_start() argument + 1; 0: never called */
    uint32_t switched;          /* 1: scheduler_start() reached its switch_to() */
    uint32_t first_tick_pd1;    /* preempt_disabled at this CPU's first tick + 1 */
};
extern volatile struct sched_start_probe sched_start_seen[];
#endif

/*
 * Get scheduler statistics.
 */
struct sched_stats {
    uint32_t task_count;        /* Number of tasks in system */
    uint32_t ready_count;       /* Number of ready tasks (all CPUs) */
    uint64_t context_switches;  /* Total context switches */
    uint64_t timer_ticks;       /* Total timer interrupts */
};

void scheduler_get_stats(struct sched_stats *stats);

/*
 * Migrate a task to a different CPU.
 *
 * @task:       Task to migrate (must not be running)
 * @target_cpu: Destination CPU ID
 *
 * Returns: 0 on success (moved, already there, or the placement hint of a
 * BLOCKED/TERMINATED task written); 1 if the task is READY but on no run
 * queue, i.e. between another mover's dequeue and enqueue, and was not
 * moved (assigned_cpu is left to that mover's enqueue; retry to move it);
 * -1 on error (running, affinity, bad CPU).
 */
int sched_migrate_task(struct task *task, uint32_t target_cpu);

/*
 * Add a task to a specific CPU's run queue.
 *
 * @task: Task to add (must be in READY state)
 * @cpu:  Target CPU ID
 *
 * Returns: 0 when queued. -1 if the task is not READY or `cpu` is not
 * running (cpu_is_online; prints a WARN): the task is on no queue and still
 * belongs to the caller, which adds it elsewhere or frees it with
 * scheduler_terminate_task() and then task_destroy().
 */
int scheduler_add_task_to_cpu(struct task *task, uint32_t cpu);

/*
 * Queue a task that was just woken (task_wake_locked). Never refuses,
 * because a waker has nobody to report to: an unpinned task goes to a
 * running CPU, a pinned one to its own CPU's queue even while that CPU is
 * off. It stays there, and the CPU runs it once it is restarted (#1692,
 * #1733). If that queue is closed (struct cpu_runqueue), nothing can ever run
 * the task: it is TERMINATED, and a WARN names it.
 *
 * scheduler_wake_task places an unpinned task by policy,
 * scheduler_wake_task_on on `cpu` if that is running.
 */
void scheduler_wake_task(struct task *task);
void scheduler_wake_task_on(struct task *task, uint32_t cpu);

/*
 * scheduler_wake_task_on() in two steps, for a waker that has to undo
 * something first (pi_mutex_unlock). sched_try_wake_task_on: false if no queue
 * takes the task. It is then still READY and in the caller's hands, so nobody
 * kills it or frees its slot, until the caller ends it with
 * sched_end_refused_task(), which prints. Its slot: enum task_slot_fate.
 */
bool sched_try_wake_task_on(struct task *task, uint32_t cpu);
void sched_end_refused_task(struct task *task);

/*
 * Print scheduler state to UART (for debugging).
 */
void scheduler_dump(void);

/*
 * Timer tick handler.
 *
 * Called from timer interrupt handler. Decrements time slice
 * and triggers preemption when it expires.
 */
void scheduler_tick(void);

/*
 * Hardware-tick bookkeeping (#1047). The ARM timer ISR calls
 * sched_note_hw_tick() so a COOP_PREEMPT build with a working
 * hardware tick doesn't also synthesize a cooperative tick for the
 * same period. sched_last_tick_cntpct() returns the CNTPCT value of
 * the most recent tick on `cpu` from either source (0 before the
 * first one); used by tests and diagnostics.
 */
void sched_note_hw_tick(uint32_t cpu);
uint64_t sched_last_tick_cntpct(uint32_t cpu);

/*
 * Context switch (implemented in assembly).
 *
 * Saves context of 'old' task, restores context of 'new' task.
 * Returns to new task's saved PC.
 *
 * Return value (#1213): when a task resumes from its own earlier
 * switch_to() call, the call returns the task this CPU switched away from
 * to get here (the `old` argument of the switch_to that resumed it), so
 * the resumed side can complete that task's switch-out with
 * sched_finish_switch(). A brand-new task receives the same pointer as
 * the third argument of task_entry_trampoline.
 *
 * @old: Task to save context from (may be NULL on first switch)
 * @new: Task to restore context to
 */
extern struct task *switch_to(struct task *old, struct task *new);

/*
 * Complete the switch-out of `prev` on this CPU (#1213): store-release
 * prev->on_cpu = 0. Called on the incoming task's stack after switch_to;
 * NULL is ignored. After it, this CPU no longer reads or writes prev's
 * context or stack, and task_destroy() may reclaim prev.
 */
void sched_finish_switch(struct task *prev);

/*
 * Core isolation for real-time / latency-sensitive workloads.
 *
 * Isolated cores only run tasks that are explicitly pinned to them
 * via cpu_affinity. Tasks with CPU_AFFINITY_ANY skip isolated cores.
 */

/*
 * Isolate a core from general scheduling.
 *
 * @cpu: CPU ID to isolate (cannot be CPU 0)
 *
 * Returns: 0 on success, -1 if invalid or CPU 0
 */
int sched_isolate_core(uint32_t cpu);

/*
 * Remove core isolation, returning it to general scheduling.
 *
 * @cpu: CPU ID to un-isolate
 *
 * Returns: 0 on success, -1 if invalid CPU
 */
int sched_unisolate_core(uint32_t cpu);

/*
 * Check if a core is isolated.
 *
 * @cpu: CPU ID to check
 *
 * Returns: 1 if isolated, 0 if not (or invalid CPU)
 */
int sched_is_core_isolated(uint32_t cpu);

/*
 * Get the bitmask of isolated cores.
 *
 * Returns: Bitmask where bit N is set if CPU N is isolated
 */
uint32_t sched_get_isolated_cores(void);

/*
 * Set task CPU affinity.
 *
 * @task: Task to modify
 * @cpu:  CPU ID to pin to, or CPU_AFFINITY_ANY for any non-isolated core
 *
 * A READY task is moved to the new CPU (sched_migrate_task). If it is in
 * another mover's hands (a steal, rebalance or wake between dequeue and
 * enqueue) the move is retried for up to SCHED_AFFINITY_TRANSIT_US, and
 * once more after that. A READY task on no queue and in nobody's transit
 * (created and not queued yet, or taken off its queue by its owner) is not
 * moved: the affinity is recorded, its owner's enqueue places it by it, and
 * the call returns 0.
 *
 * Returns: 0 on success, -1 if invalid CPU, 1 if the affinity was recorded
 * but the task was still in transit when the retry time ran out, so it was
 * not moved (it stays on the CPU its mover queues it on until it is
 * migrated again).
 */
#define SCHED_AFFINITY_TRANSIT_US  100000u
int sched_set_task_affinity(struct task *task, uint32_t cpu);

/*
 * Call fn(arg) if `task` is the caller or waits in this CPU's run queue, and
 * keep it from running anywhere until fn returns. Returns whether fn was
 * called. fn runs with IRQs masked and the rq_lock held: it must be short and
 * must not print, sleep, wake a task or take a lock. It must not use the
 * task's saved context either: a queued task can still be switching out on
 * the CPU it leaves (on_cpu is 1), with its registers not saved yet.
 */
bool sched_call_while_stopped(const struct task *task, void (*fn)(void *),
                              void *arg);

#ifdef CONFIG_AI_SCHEDULER
/*
 * AI priority actions (#1069). An AI policy's priority_adj (0 lower,
 * 1 keep, 2 raise) moves the task one kernel priority level from its
 * current effective priority. The result is stored in
 * task->ai_priority and used as the base of later effective-priority
 * recomputes until the task's next decision. A decision taken while the
 * task runs on a priority borrowed through a pi_mutex (#1103) sets no
 * level.
 *
 * sched_ai_step_priority: pure level step, exposed for tests.
 * sched_ai_apply_priority_action: called by the AI policies' assign_cpu.
 * sched_ai_set_priority_actions(false): placement-only mode, the
 *   behaviour before #1069 (AI decisions pick a CPU only). Shell:
 *   `sched ai-prio on|off`.
 */
uint8_t sched_ai_step_priority(uint8_t current, uint8_t priority_adj);
void sched_ai_apply_priority_action(struct task *task, uint8_t priority_adj);
void sched_ai_set_priority_actions(bool enabled);
bool sched_ai_priority_actions_enabled(void);
#endif

#if defined(CONFIG_SWO_DIAG)
/*
 * SWO_DIAG (#1262, debug only): print where each of `tasks` is (state,
 * on_cpu, run queue, switch_in_waiting, current) and every CPU's current
 * task, switch_in_waiting entry, queue and tick/schedule/idle counters. A
 * later call also prints the counter deltas since the previous call.
 */
void sched_swo_diag_dump(const char *tag, struct task *const *tasks, uint32_t n);
void sched_swo_diag_prelude_report(const char *tag, uint32_t min_us);

/*
 * Per-CPU beacon: the last point this CPU passed in task_exit()/schedule(),
 * one argument (a task id) and when. Read by the dump, so a CPU that is not
 * running its queue shows where it is and for how long.
 */
#define SWO_PH_NONE         0   /* outside schedule() */
#define SWO_PH_ENTER        1   /* schedule() entered, before the rq lock */
#define SWO_PH_REAP         2   /* zombie reaper: task_destroy_gen(arg) running */
#define SWO_PH_LOCKED       3   /* holds its rq lock, picking */
#define SWO_PH_WINDOW       4   /* unlocked, before switch_to(arg = next) */
#define SWO_PH_EXIT         5   /* task_exit(arg), IRQs masked, before TERMINATED */
#define SWO_PH_EXIT_SCHED   6   /* task_exit(arg): TERMINATED, calling schedule() */
/* Every per-CPU SWO_DIAG word of one CPU, in that CPU's own cache lines
 * (#1263; these were sixteen packed arrays). The owner writes; the dump
 * and the prelude report read from another CPU. */
struct swo_diag_percpu {
    volatile uint32_t phase;
    volatile uint32_t phase_arg;
    volatile uint64_t phase_t;
    /* Zombie reaper timing: longest task_destroy_gen and how many took > 1 ms. */
    volatile uint32_t reap_max_us;
    volatile uint32_t reap_max_id;
    volatile uint32_t reap_slow;
    /* schedule() prelude timing (entry to holding the rq lock, tick masked):
     * longest total, longest steal attempt with its probe count, longest
     * wait for the CPU's own rq lock, and how many preludes took over 1 ms.
     * Reset by sched_swo_diag_prelude_report(). */
    volatile uint32_t pre_max_us;
    volatile uint32_t steal_max_us;
    volatile uint32_t steal_max_probes;
    volatile uint32_t lockw_max_us;
    /* For the longest wait: failed try-lock spins, the lock word and the
     * recorded owner when the wait began, and the owner 1 ms into it. A
     * long wait with few spins means the waiting CPU was not executing. */
    volatile uint32_t lockw_spins;
    volatile uint32_t lockw_word0;
    volatile uint32_t lockw_own0;
    volatile uint32_t lockw_own1;
    volatile uint32_t pre_slow;
    volatile uint32_t steal_probes;
} CACHE_LINE_ALIGNED;
CACHE_LINE_ASSERT_PADDED(struct swo_diag_percpu);
extern struct swo_diag_percpu swo_pc[MAX_CPUS];
uint64_t swo_diag_stamp(void);
#define SWO_PHASE(cpu, ph, arg)                                 \
    do {                                                        \
        uint32_t swo_c_ = (cpu);                                \
        swo_pc[swo_c_].phase_arg = (uint32_t)(arg);           \
        swo_pc[swo_c_].phase_t = swo_diag_stamp();              \
        swo_pc[swo_c_].phase = (ph);                          \
    } while (0)
#else
#define SWO_PHASE(cpu, ph, arg) ((void)0)
#endif

#endif /* SCHED_H */
