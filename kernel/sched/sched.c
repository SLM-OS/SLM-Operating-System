/*
 * sched.c - Per-core priority scheduler for SLM-OS
 *
 * Each CPU has its own run queue ordered by effective priority (highest first).
 * Within the same priority, tasks are scheduled FIFO.
 *
 * Each CPU has its own run queue lock, reducing contention for multi-core
 * scheduling. Global statistics use atomic operations or accept benign races.
 */

#include "sched.h"
#include "sched_policy.h"
#include "sched_trace.h"
#ifdef CONFIG_AI_SCHEDULER
#include "sched_trace_ai.h"
#endif
#include "task.h"
#include "uart.h"
#include "debug.h"
#include "platform.h"
#include "smp.h"
#if !defined(PLATFORM_X86_64)
#include "pmu.h"
#endif
#include "spinlock.h"
#include "lockdep.h"
#include "slm_ffi.h"
#include "gic.h"
#include "timer.h"
#include "cache.h"
#include "preempt.h"
#if !defined(PLATFORM_X86_64)
#include "vmm.h"
#endif
#include "string.h"
#include "runtime_model.h"
#if CONFIG_WORK_STEALING
#include "steal_deque.h"
#endif
#include "steal_race.h"     /* S2 RACE_INJECT ids; empty points without RACE_INJECT */
#include "slot_trace.h"
#include "switch_check.h"
#include "percpu_layout.h"
#include "pd_witness.h"
#include "race_inject.h"
#include "pd_race_points.h"
/* Unconditional: the #1216 window hooks and their STEAL_WIN_* reasons
 * are referenced from schedule() in every configuration (they are
 * empty functions without work stealing). */
#include "steal_trace.h"
#include "race_points_s3.h"
#include <stdint.h>

/* Deadline boost thresholds (in nanoseconds) */
#define DEADLINE_CRITICAL_NS    (10 * 1000000ULL)   /* 10ms - boost to CRITICAL */
#define DEADLINE_HIGH_NS        (50 * 1000000ULL)   /* 50ms - boost to HIGH */
#define DEADLINE_BOOST_NS       (100 * 1000000ULL)  /* 100ms - boost +1 */

#define SCHED_BALANCE_DEFAULT_ENABLED          1u
#define SCHED_BALANCE_DEFAULT_MIN_TARGET_READY 2u
#define SCHED_BALANCE_DEFAULT_MIN_ACTIVE_CPUS  2u
#define SCHED_BALANCE_DEFAULT_IMBALANCE_NUM    3u
#define SCHED_BALANCE_DEFAULT_IMBALANCE_DEN    2u

static void sched_set_default_deadline_thresholds(
    struct sched_runtime_deadline_thresholds *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->feature_version = SCHED_MODEL_FEATURE_VERSION_V1;
    cfg->action_version = SCHED_MODEL_ACTION_VERSION_V1;
    cfg->critical_ns = DEADLINE_CRITICAL_NS;
    cfg->high_ns = DEADLINE_HIGH_NS;
    cfg->boost_ns = DEADLINE_BOOST_NS;
}

/* External functions from task.c */
extern void task_set_current(struct task *task);
extern void task_destroy(struct task *task);

/*
 * Per-CPU preemption disable flag.
 *
 * Set during the critical window in schedule() between releasing the
 * run queue lock and completing the context switch. scheduler_tick()
 * checks this flag and skips calling schedule() if set.
 *
 * Without this, a timer IRQ firing in the window between rq_unlock
 * and switch_to causes a reentrant schedule() that corrupts state:
 * - x86-64: task_current() returns the wrong task (set before switch)
 * - ARM64 (Pi 5): deadlock during UART output after DAIF unmask fix
 *
 * This is the cross-platform equivalent of Linux's preempt_count.
 */
/* One cache line per CPU (cacheline.h, #1263): the owner stores its flag
 * twice per schedule() and idle CPUs poll every victim's flag in
 * sched_try_steal. resched_trampoline (vectors.S) indexes it with
 * CACHE_LINE_SHIFT. Declared in sched.h; no local externs. */
percpu_int_t preempt_disabled[MAX_CPUS];

/* Per-CPU run queue locks — always in cacheable memory.
 * Separated from cpu_runqueue because exclusive load/store (ldaxr/stxr)
 * used by spinlocks needs cacheable memory. One cache line per lock
 * (SPINLOCK_ARRAY, #1263): a lock that shares its line with another CPU's
 * lock can starve on a free lock. */
static SPINLOCK_ARRAY(rq_lock, MAX_CPUS);

#if CONFIG_WORK_STEALING
/*
 * Per-CPU stealable task deque (#59 Phase B). One
 * entry per CPU. Tasks are pushed here (in addition to the linked-list
 * run queue) when scheduler_add_task_to_cpu is called with a task whose
 * cpu_affinity is CPU_AFFINITY_ANY. Idle CPUs drain these in
 * sched_try_steal() before going to WFE.
 *
 * The deque may contain stale pointers (tasks that have since run or
 * been terminated); sched_try_steal() validates under victim's rq_lock
 * and the per-slot generation counter (#139) before accepting a steal.
 *
 * Placement: cacheable BSS on every platform; the caches are coherent
 * (docs/adr/0007-cross-cpu-coherency.md, #1193).
 *
 * Locking: see `steal_deque_lock[MAX_CPUS]` below. The deque's own
 * `steal_deque_*` functions are lockless and the callers in sched.c
 * are responsible for serializing access. The steal_deque_t used to
 * embed its own spinlock, but on Jetson `SPINLOCK_SKIP_LOCKING` made
 * that lock a no-op, so concurrent push/pop/steal could corrupt the
 * deque — observed as Instruction Abort at ELR=0x0 during `bench
 * stealing` on jetson-nano-2. The external-lock pattern matches
 * `rq_lock[]`: the lock lives in cacheable memory and uses real
 * exclusive monitors on every platform that supports them.
 */
static steal_deque_t cpu_steal_deques[MAX_CPUS];

/* Per-CPU steal-deque locks. Cacheable so exclusive-monitor
 * primitives work on every platform, unlike the embedded lock in
 * steal_deque_t which was neutered by SPINLOCK_SKIP_LOCKING on
 * Jetson. Acquire the victim's lock before any steal_deque_*
 * operation; never held across other locks. */
static SPINLOCK_ARRAY(steal_deque_lock, MAX_CPUS);

/* Failure-reason trace for `bench stealing` (#1203). Layout, writers
 * and the visibility argument are in steal_trace.h. Cacheable BSS on
 * every platform: steal_trace[c] is written only by CPU c inside
 * sched_try_steal, steal_trace_dq[v] only under steal_deque_lock[v]. */
static struct steal_trace_cpu steal_trace[MAX_CPUS];
static struct steal_trace_dq steal_trace_dq[MAX_CPUS];
static volatile uint32_t steal_trace_run;  /* 0 = never armed */

/* Victim-side preempt_disabled window trace (#1216); see steal_trace.h.
 * steal_pdwin[c] is written only by CPU c. The bin bounds and t0 are
 * written by sched_steal_trace_arm() before its release store of the
 * run number. */
#define STEAL_TRACE_WATCH 1U
static struct steal_pdwin_cpu steal_pdwin[MAX_CPUS];
static uint64_t steal_ph_bound[STEAL_PH_BINS - 1];
static uint64_t steal_woff_bound[STEAL_WOFF_BINS - 1];
static volatile uint64_t steal_trace_t0_cnt;
#endif /* CONFIG_WORK_STEALING */

#if defined(CONFIG_SWO_DIAG)
/* SWO_DIAG (#1262): who holds each rq lock. (holder cpu + 1) | (source line
 * << 8), written by the holder right after it takes the lock and cleared
 * right before it releases it; 0 = not held, or held by a site that does
 * not record. Read without the lock by a waiter, as a diagnostic only. */
static percpu_u32_t swo_rq_owner[MAX_CPUS];   /* one line per CPU, like the lock */
#define SWO_RQ_OWN(c, line) \
    (swo_rq_owner[(c)].v = (cpu_id() + 1U) | ((uint32_t)(line) << 8))
#define SWO_RQ_DISOWN(c)    (swo_rq_owner[(c)].v = 0)
#else
#define SWO_RQ_OWN(c, line) ((void)0)
#define SWO_RQ_DISOWN(c)    ((void)0)
#endif

/* Lock helpers that use the correct lock for a given CPU */
static inline irq_flags_t rq_lock_irqsave_l(uint32_t cpu, uint32_t line)
{
    irq_flags_t f = spin_lock_irqsave(SPINLOCK_AT(rq_lock, cpu));
    (void)line;
    SWO_RQ_OWN(cpu, line);
    SLOT_TRACE_RQ_LOCKED(cpu);
    return f;
}
#define rq_lock_irqsave(cpu) rq_lock_irqsave_l((cpu), __LINE__)
static inline void rq_unlock_irqrestore(uint32_t cpu, irq_flags_t flags)
{
    SLOT_TRACE_RQ_UNLOCKING(cpu);
    SWO_RQ_DISOWN(cpu);
    spin_unlock_irqrestore(SPINLOCK_AT(rq_lock, cpu), flags);
}

/* For schedule(), which masks first and then reads its CPU id (#1242). */
static inline void rq_lock_masked_l(uint32_t cpu, uint32_t line)
{
    spin_lock(SPINLOCK_AT(rq_lock, cpu));
    (void)line;
    SWO_RQ_OWN(cpu, line);
    SLOT_TRACE_RQ_LOCKED(cpu);
}
#define rq_lock_masked(cpu) rq_lock_masked_l((cpu), __LINE__)
static inline void rq_unlock_masked(uint32_t cpu)
{
    SLOT_TRACE_RQ_UNLOCKING(cpu);
    SWO_RQ_DISOWN(cpu);
    spin_unlock(SPINLOCK_AT(rq_lock, cpu));
}

/* The tick-class mask (IRQ, plus FIQ under PI5_FIQ_TIMER) lives in
 * spinlock.h as irq_save_tick(), shared with task_current() (#1505). */
#define sched_irq_save() irq_save_tick()

/*
 * Per-CPU run queue access. The run queues live in cacheable BSS
 * (sched.cpu_fallback) on every platform.
 */
/* Forward declaration — defined below after sched struct */
static inline struct cpu_runqueue *cpu_rq(uint32_t cpu);

/*
 * The locks of another CPU (#1733). A CPU that faults inside its scheduler
 * stops with its rq_lock held, and nobody can release it: whoever then waits
 * for the lock waits for ever, with interrupts masked. So every path that
 * takes the rq_lock or the steal_deque_lock of a CPU other than its own does
 * it through rq_lock_remote() / remote_lock(), which give up instead. The own
 * CPU's lock is taken plainly: this CPU is not dead.
 *
 * A lock counts as lost once it has been held for RQ_DEAD_LOCK_MS while its
 * CPU was not running. The live CPUs hold it for microseconds. The first
 * waiter to find that closes the queue, so that only it pays the wait. The
 * lock itself stays held and what it protects stays as it is.
 */
#define RQ_DEAD_LOCK_MS     500u

/* struct cpu_runqueue's `closed`. */
enum rq_closed {
    RQ_OPEN,
    RQ_ABANDONED,       /* its tasks may still be linked: nobody else ends them */
    RQ_SETTLED,         /* sched_settle_dead_cpu() took every task off it */
};

/* The compiler keeps the stores before and after it in order. Enough for
 * whoever looks at the queue of a CPU that stopped (empty_dead_queue): what
 * the CPU stored before it stopped is seen, in program order. */
#define RQ_LINK_ORDER()     __asm__ volatile("" ::: "memory")

static inline void lock_wait_relax(void)
{
#if defined(PLATFORM_X86_64)
    __asm__ volatile("pause" ::: "memory");
#else
    __asm__ volatile("yield" ::: "memory");
#endif
}

static __attribute__((noinline)) bool remote_lock_slow(spinlock_t *l, uint32_t cpu)
{
    uint64_t stopped_at = 0;        /* first look that found `cpu` stopped */
    for (;;) {
        for (uint32_t i = 0; i < 64u; i++) {
            if (__atomic_load_n(&l->lock, __ATOMIC_RELAXED) == 0 && spin_trylock(l)) {
                return true;
            }
            lock_wait_relax();
        }
        if (cpu_is_online(cpu)) {
            stopped_at = 0;
            continue;
        }
        if (__atomic_load_n(&cpu_rq(cpu)->closed, __ATOMIC_RELAXED)) {
            return false;
        }
        const uint64_t now = timer_get_count();
        if (stopped_at == 0) {
            stopped_at = now;
        } else if (now - stopped_at > timer_get_frequency() / 1000u * RQ_DEAD_LOCK_MS) {
            uint32_t open = RQ_OPEN;
            (void)__atomic_compare_exchange_n(&cpu_rq(cpu)->closed, &open,
                                              RQ_ABANDONED, false,
                                              __ATOMIC_RELAXED, __ATOMIC_RELAXED);
            return false;
        }
    }
}

/* Take `l`, a lock that `cpu` also takes. False if `cpu` died with it. IRQs
 * masked. */
static inline bool remote_lock(spinlock_t *l, uint32_t cpu)
{
    lockdep_spin_wait(l);           /* a blocking acquire, for its checks */
    return spin_trylock(l) || remote_lock_slow(l, cpu);
}

/* After an rq_lock was taken: false, with the lock released, if the queue is
 * closed. */
static inline bool rq_is_usable(uint32_t cpu, uint32_t line)
{
    (void)line;
    if (__atomic_load_n(&cpu_rq(cpu)->closed, __ATOMIC_RELAXED)) {
        spin_unlock(SPINLOCK_AT(rq_lock, cpu));
        return false;
    }
    SWO_RQ_OWN(cpu, line);
    return true;
}

/* As rq_lock_masked(), for any CPU's queue. False: the queue is closed, and
 * nothing is held. Release with rq_unlock_masked(). */
static inline bool rq_lock_remote_l(uint32_t cpu, uint32_t line)
{
    if (!remote_lock(SPINLOCK_AT(rq_lock, cpu), cpu) || !rq_is_usable(cpu, line)) {
        return false;
    }
    SLOT_TRACE_RQ_LOCKED(cpu);
    return true;
}
#define rq_lock_remote(cpu) rq_lock_remote_l((cpu), __LINE__)

/* A second queue while the first is held, in CPU id order: the same lockdep
 * class, marked as a deliberate nesting. Release with a plain spin_unlock(),
 * after SWO_RQ_DISOWN(). */
static inline bool rq_lock_remote_nested_l(uint32_t cpu, uint32_t line)
{
    spinlock_t *l = SPINLOCK_AT(rq_lock, cpu);
    lockdep_spin_wait_nested(l, 1);
    return (spin_trylock(l) || remote_lock_slow(l, cpu)) && rq_is_usable(cpu, line);
}
#define rq_lock_remote_nested(cpu) rq_lock_remote_nested_l((cpu), __LINE__)

/*
 * Global scheduler state.
 *
 * Lock strategy: Each CPU run queue has its own lock for local operations.
 * Cross-queue operations (migration) lock both queues in CPU ID order
 * to prevent deadlock. Global statistics are racy but acceptable.
 */
static struct {
    struct cpu_runqueue cpu_fallback[MAX_CPUS];
    uint32_t task_count;                 /* Total tasks (racy but OK for stats) */
    uint64_t context_switches;           /* Total switches (racy but OK) */
    uint64_t timer_ticks;                /* Timer interrupts (racy but OK) */
    uint32_t isolated_cores;             /* Bitmask of isolated cores */
    int initialized;                     /* Scheduler initialized flag */
} sched;

/* ============================================================================
 * AI scheduler counters (M5) — guarded by CONFIG_AI_SCHEDULER
 * ============================================================================ */

#ifdef CONFIG_AI_SCHEDULER

/* Deadline miss tracking: rolling window of last 100 completions */
static struct {
    uint32_t miss_count;              /* Misses in current window */
    uint32_t total_count;             /* Total completions */
    uint8_t  window[100];             /* Ring buffer: 0=hit, 1=miss */
    uint32_t window_idx;              /* Next write position */
} ai_deadline_stats;

/* Completion latency tracking */
static struct {
    uint64_t cumulative_ns;           /* Sum of all task latencies */
    uint32_t count;                   /* Number of completions */
} ai_latency_stats;

/* Top-8 task cache: updated periodically in scheduler_tick().
 *
 * Each entry stores the task pointer alongside the captured `generation`
 * value at publish time. `task_destroy` (kernel/sched/task.c) bumps
 * `task->generation` when a slot is freed, so a stale entry whose
 * captured generation no longer matches the slot's current generation is
 * silently filtered out by `sched_ai_get_top_tasks` before any field is
 * dereferenced by AI feature extraction. Without that check the
 * extractor would read fields belonging to a recycled task (or zeros
 * post-destroy), feeding stale features to the AI scheduler. */
#include "ai_types.h"
static struct {
    struct task *tasks[AI_STATE_NUM_TASKS];
    uint32_t generations[AI_STATE_NUM_TASKS];
    uint32_t count;
    uint64_t last_update_tick;
} ai_top_tasks;

#define AI_TOP_TASKS_UPDATE_INTERVAL 10  /* Update every 10 ticks (100ms) */

/*
 * Update the top-8 task cache by scanning all run queues.
 * Called from scheduler_tick() on CPU 0 every N ticks.
 *
 * Locking: acquires each CPU's rq_lock one at a time, walks that queue,
 * then releases before moving on. Never holds more than one rq_lock at a
 * time (avoids starving other CPUs and prevents deadlock). The staging
 * buffer accumulates across CPUs; only the final snapshot is published
 * to ai_top_tasks so FFI consumers never see a half-built list.
 */
static void ai_update_top_tasks(void)
{
    struct task *staging[AI_STATE_NUM_TASKS];
    uint32_t staging_gen[AI_STATE_NUM_TASKS];
    uint32_t count = 0;

    for (uint32_t c = 0; c < cpu_count; c++) {
        irq_flags_t flags = irq_save();
        if (!rq_lock_remote(c)) {
            irq_restore(flags);
            continue;
        }
        struct cpu_runqueue *rq = cpu_rq(c);
        struct task *t = rq->head;

        while (t) {
            if (count < AI_STATE_NUM_TASKS) {
                staging[count] = t;
                /* Capture generation under rq_lock so it pairs with the
                 * task pointer; task_destroy bumps generation while
                 * holding task_lock + the owning rq_lock, so a captured
                 * (t, gen) pair is consistent with the task's identity at
                 * this instant. */
                staging_gen[count] = t->generation;
                count++;
            } else {
                uint32_t min_idx = 0;
                uint8_t min_pri = staging[0]->effective_priority;
                for (uint32_t i = 1; i < AI_STATE_NUM_TASKS; i++) {
                    if (staging[i]->effective_priority < min_pri) {
                        min_pri = staging[i]->effective_priority;
                        min_idx = i;
                    }
                }
                if (t->effective_priority > min_pri) {
                    staging[min_idx] = t;
                    staging_gen[min_idx] = t->generation;
                }
            }
            t = t->next;
        }

        rq_unlock_irqrestore(c, flags);
    }

    for (uint32_t i = 0; i < count; i++) {
        ai_top_tasks.tasks[i] = staging[i];
        ai_top_tasks.generations[i] = staging_gen[i];
    }
    ai_top_tasks.count = count;
    ai_top_tasks.last_update_tick = sched.timer_ticks;
}

/*
 * Record a task completion for deadline/latency tracking.
 * Called from task_exit path (via sched_ai_record_completion).
 */
void sched_ai_record_completion(struct task *task)
{
    if (!task) return;

    uint64_t now = slm_get_time_ns();
    task->completion_time_ns = now;

    /* Deadline miss tracking */
    if (task->deadline_ns > 0) {
        uint8_t missed = (now > task->deadline_ns) ? 1 : 0;

        /* Update rolling window */
        uint32_t idx = ai_deadline_stats.window_idx % 100;
        /* Subtract old value from running count */
        if (ai_deadline_stats.total_count >= 100) {
            ai_deadline_stats.miss_count -= ai_deadline_stats.window[idx];
        }
        ai_deadline_stats.window[idx] = missed;
        ai_deadline_stats.miss_count += missed;
        ai_deadline_stats.window_idx++;
        ai_deadline_stats.total_count++;
    }

    /* Latency tracking */
    if (task->arrival_time_ns > 0) {
        uint64_t latency = now - task->arrival_time_ns;
        ai_latency_stats.cumulative_ns += latency;
        ai_latency_stats.count++;
    }
}

/*
 * Integer accessors for ai_state.c (state vector extraction).
 * Return raw integer values — float conversion happens in ai_state.c
 * (which is compiled without -mgeneral-regs-only).
 */
void sched_ai_get_utilization_raw(uint32_t cpu, uint64_t *running, uint64_t *total)
{
    struct cpu_runqueue *rq = cpu_rq(cpu);
    *running = rq->running_ticks;
    *total = rq->total_ticks;
}

void sched_ai_get_deadline_miss_raw(uint32_t *misses, uint32_t *window_size)
{
    *misses = ai_deadline_stats.miss_count;
    uint32_t ws = ai_deadline_stats.total_count;
    if (ws > 100) ws = 100;
    *window_size = ws;
}

void sched_ai_get_latency_raw(uint64_t *cumulative_ns, uint32_t *count)
{
    *cumulative_ns = ai_latency_stats.cumulative_ns;
    *count = ai_latency_stats.count;
}

uint32_t sched_ai_get_top_tasks(struct task **out, uint32_t max)
{
    uint32_t n = ai_top_tasks.count;
    if (n > max) n = max;
    uint32_t valid = 0;
    for (uint32_t i = 0; i < n; i++) {
        struct task *t = ai_top_tasks.tasks[i];
        uint32_t captured_gen = ai_top_tasks.generations[i];
        /* Skip entries whose owning task slot has been recycled since the
         * last ai_update_top_tasks() snapshot. task_destroy bumps
         * generation, so a mismatch here means the pointer no longer
         * refers to the task that was on the run queue when we sampled. */
        if (t && __atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) == captured_gen) {
            out[valid++] = t;
        }
    }
    return valid;
}

#endif /* CONFIG_AI_SCHEDULER */

/* Per-CPU diagnostic counters for cross-CPU dispatch debugging,
 * declared in sched_diag.h: one cache line per CPU (#1263). */
struct sched_diag_cpu sched_diag[MAX_CPUS];

/* cpu_rq() implementation — must be after sched struct definition */
static inline struct cpu_runqueue *cpu_rq(uint32_t cpu)
{
    return &sched.cpu_fallback[cpu];
}

/*
 * Public accessor for cpu_rq — used by external policies (sched_heuristic.c,
 * sched_ai.c) that need to inspect run queue state for CPU assignment.
 */
struct cpu_runqueue *sched_cpu_rq(uint32_t cpu)
{
    return cpu_rq(cpu);
}

/* Zero a whole run queue (#1045); see sched.h. */
void sched_runqueue_clear(struct cpu_runqueue *rq)
{
    if (!rq) return;
    volatile uint8_t *p = (volatile uint8_t *)rq;
    for (size_t i = 0; i < sizeof(*rq); i++) {
        p[i] = 0;
    }
}

/*
 * Complete prev's switch-out on this CPU (#1213); see sched.h.
 *
 * Ordering: this store-release is executed by the CPU that ran prev,
 * after switch_to() has written prev's callee-saved registers, SP and
 * FP/SIMD state into prev->context and after the last access to prev's
 * stack (switch_to has already moved SP to the incoming task). A
 * destroyer that reads on_cpu == 0 with a load-acquire therefore sees
 * all of those accesses complete before its own writes to the slot and
 * the stack pages (see task_destroy).
 */
void sched_finish_switch(struct task *prev)
{
    if (prev) {
        SWITCH_CHECK_OUT(prev);
        __atomic_store_n(&prev->on_cpu, 0, __ATOMIC_RELEASE);
    }
}

/* ============================================================================
 * Policy registry and active policy
 * ============================================================================ */

static const struct sched_policy_ops *policy_registry[SCHED_POLICY_MAX];
static int policy_registry_count;

static const struct sched_policy_ops *active_policy = &sched_policy_heuristic;

int sched_register_policy(const struct sched_policy_ops *policy)
{
    if (!policy || !policy->name || !policy->assign_cpu) {
        return -1;
    }
    if (policy_registry_count >= SCHED_POLICY_MAX) {
        WARN("Policy registry full, cannot register '%s'", policy->name);
        return -1;
    }
    policy_registry[policy_registry_count++] = policy;
    return 0;
}

int sched_set_policy(const struct sched_policy_ops *policy)
{
    if (!policy || !policy->assign_cpu) {
        return -1;
    }

    /* Hold IRQs disabled for the entire operation — init, swap, shutdown,
     * and log. On Pi 5, enabling IRQs mid-switch allows a timer tick that
     * can context-switch away from the caller. If the idle task then runs
     * with IRQs masked (Pi 5 secondary idle skips daifclr), the caller
     * never resumes. */
    irq_flags_t flags = irq_save();

    /* Init the new policy before swapping (may fail) */
    if (policy->init) {
        int ret = policy->init();
        if (ret < 0) {
            irq_restore(flags);
            WARN("Policy '%s' init failed (%d)", policy->name, ret);
            return -1;
        }
    }

    const struct sched_policy_ops *old = active_policy;
    active_policy = policy;

    /* Shut down old policy after swap */
    if (old && old->shutdown) {
        old->shutdown();
    }

    irq_restore(flags);

    INFO("Scheduler policy: %s -> %s",
         old ? old->name : "(none)", policy->name);
    return 0;
}

const char *sched_get_policy(void)
{
    return active_policy ? active_policy->name : "none";
}

const struct sched_policy_ops *sched_find_policy(const char *name)
{
    if (!name) return NULL;
    for (int i = 0; i < policy_registry_count; i++) {
        if (strcmp(policy_registry[i]->name, name) == 0) {
            return policy_registry[i];
        }
    }
    return NULL;
}

int sched_policy_count(void)
{
    return policy_registry_count;
}

const struct sched_policy_ops *sched_policy_get(int index)
{
    if (index < 0 || index >= policy_registry_count) {
        return NULL;
    }
    return policy_registry[index];
}

/*
 * Idle task - runs when no other tasks are ready.
 * Each CPU has its own idle task.
 */
/*
 * Switch-in deferral (#1234, ADR 0008 part 2). switch_in_waiting[c] is the
 * task CPU c's last schedule() could not switch in because the CPU that ran
 * it had not yet released it (on_cpu still set), when no other queued task
 * was ready either; NULL otherwise. Written only by CPU c under rq_lock[c];
 * read only by c's idle loop, outside the lock, as a hint: tasks live in the
 * static task_table, the poll on w->on_cpu is bounded, and the schedule()
 * that follows decides under the lock.
 */
PERCPU_CELL_TYPE(percpu_task_hint_t, struct task *volatile);
static percpu_task_hint_t switch_in_waiting[MAX_CPUS];   /* one cache line per CPU (#1263) */

#if defined(CONFIG_SWO_DIAG)
/* Per-CPU SWO_DIAG words, one struct (whole cache lines) per CPU (#1263);
 * the type and its fields are in sched.h. */
struct swo_diag_percpu swo_pc[MAX_CPUS];
static inline uint32_t swo_diag_us(uint64_t t0)
{
    return (uint32_t)((timer_get_count() - t0) /
                      (timer_get_frequency() / 1000000U));
}
uint64_t swo_diag_stamp(void)
{
    return timer_get_count();
}
static bool swo_diag_irqs_masked(void)
{
#if defined(PLATFORM_X86_64)
    unsigned long fl;
    __asm__ volatile("pushfq; popq %0" : "=r"(fl));
    return !(fl & 0x200UL);
#else
    uint64_t daif;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    return (daif >> 7) & 1U;
#endif
}
#endif

/* Idle poll bound: about 50 us between schedule() calls while waiting. */
#define SWITCH_IN_POLL_US   50U

static void idle_poll_waiting(struct task *w)
{
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    uint64_t lim = (f / 1000000U) * SWITCH_IN_POLL_US;
    while (__atomic_load_n(&w->on_cpu, __ATOMIC_ACQUIRE) &&
           timer_get_count() - t0 < lim) {
#if defined(PLATFORM_X86_64)
        __asm__ volatile("pause" ::: "memory");
#else
        __asm__ volatile("yield" ::: "memory");
#endif
    }
}

static inline struct task *idle_waiting(uint32_t cpu)
{
    return __atomic_load_n(&switch_in_waiting[cpu].v, __ATOMIC_RELAXED);
}

/*
 * May the idle loop wait (WFI, WFE, HLT)? Called by `cpu`'s idle task, masked
 * as idle_task_func describes; `waiting` is idle_waiting(cpu). The queue head
 * is read without rq_lock: only NULL against not NULL matters, and a stale
 * answer is safe either way (idle_task_func, "own run queue").
 */
static inline bool idle_may_wait(uint32_t cpu, const struct task *waiting)
{
    return !waiting && !smp_idle_wake_seen(cpu) &&
           !__atomic_load_n(&cpu_rq(cpu)->head, __ATOMIC_RELAXED);
}

/*
 * Choose what to switch in (ADR 0008 part 2), under rq_lock[cpu] with cpu
 * pinned (part 1). `next` is the queue head (or idle). A task is ready to be
 * switched in when it is `current` or its previous CPU has released it
 * (on_cpu 0, load-acquire: the store-release in sched_finish_switch orders
 * that CPU's save of its context before our switch_to's loads). If the head
 * is not ready, run the highest-priority queued task that is, or idle when
 * none is. The CPU's own idle task needs no check: only this CPU switches it
 * in and out, so here it is current or fully switched out.
 *
 * This check is also what makes work stealing safe for a task that is still
 * on a CPU: the victim's outgoing task in its switch window (#1216) and a
 * pi_mutex waiter made READY before it switched away (#1122) can both be
 * stolen (sched_try_steal validates only queue membership under
 * rq_lock[victim]), and both are switched in here only after their old CPU
 * has saved them. Regression tests: test_steal_midswitch_outgoing_task and
 * test_pi_mutex_waiter_steal (kernel/tests/test_steal_races.c). The same
 * argument covers any other way a task becomes READY on a queue while still
 * on a CPU (a task_sleep waiter woken before it switched away, an IPC
 * waiter in block_on_queue (kernel/ipc/ipc.c) woken before it reached
 * schedule(), a task the rebalance walker moves), since the check does not
 * depend on how the task got onto the queue; those three paths have no
 * forced test of their own.
 */
static struct task *pick_ready_locked(struct cpu_runqueue *rq, uint32_t cpu,
                                      struct task *next, struct task *current)
{
    switch_in_waiting[cpu].v = NULL;
    if (next == rq->idle_task || next == current ||
        !__atomic_load_n(&next->on_cpu, __ATOMIC_ACQUIRE)) {
        return next;
    }
    sched_diag[cpu].switch_defer++;
    for (struct task *t = next->next; t; t = t->next) {
        if (t == current || !__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE)) {
            return t;
        }
    }
    switch_in_waiting[cpu].v = next;
    return rq->idle_task;
}

/*
 * The idle loop's wait, timed for the clock governor's busy rule (#39,
 * cpu_boost.c). On ARM64 it ends with the interrupt still masked, so neither
 * a handler nor a task it switches in is counted as idle. On x86-64 both run
 * before HLT returns and are counted, so a task that keeps sleeping looks idle;
 * no governor runs there but the tests'. The Pi 5's governor has no busy rule:
 * its images only wait.
 *
 * It stands between idle_task_func's masked check and its wait. All it adds
 * there is a counter read, which cannot block, print or unmask, so the argument
 * there holds: an interrupt that arrives in between is pending and ends the wait.
 *
 * The ISB keeps the second counter read behind the wait. Without it the CPU may
 * read the counter before it waits, and count nothing. The first read needs none:
 * if it comes early, a few instructions are counted as idle.
 *
 * idle_time is written by its own CPU's idle task only.
 */
#if defined(PLATFORM_RASPI5) && !defined(ENABLE_BOOT_TESTS)
#define IDLE_WAIT(cpu, insn)    __asm__ volatile(insn ::: "memory")
#else
#if defined(PLATFORM_X86_64)
#define IDLE_WAIT_SYNC          ""      /* the interrupt's IRET does it */
#else
#define IDLE_WAIT_SYNC          "\n\tisb"
#endif
#define IDLE_WAIT(cpu, insn) \
    do { \
        const uint64_t wait_from = timer_get_count(); \
        __asm__ volatile(insn IDLE_WAIT_SYNC ::: "memory"); \
        sched_diag[cpu].idle_time += timer_get_count() - wait_from; \
    } while (0)
#endif

static void idle_task_func(void *arg)
{
    (void)arg;

    while (1) {
        /* S0 forcing point (#1396, RACE_INJECT=ON test kernels only): the
         * stretch from the end of the previous pass's yield() (its
         * schedule() saw the queue empty, or idle was just switched in)
         * to the masked check below, with IRQs unmasked. An SGI taken
         * here is the lost-wake window test_wake_in_idle_pre_wfi_window
         * widens. Empty in every other build. */
        RACE_INJECT_POINT(RI_S0_IDLE_PRE_MASK);

        /* Idle-loop heartbeat, read by `ws-diag` (integration tests)
         * and `cpu` (shell) to distinguish "secondary never reached
         * idle" (counter==0) from "secondary is idling but SEV is not
         * reaching it" (counter frozen after initial iterations). */
        uint32_t idle_cpu = cpu_id();
        sched_diag[idle_cpu].idle_loops++;
        struct task *waiting;

        /* ADR 0008: while a task waits on this CPU's queue for its previous
         * CPU to release it (switch_in_waiting), skip only the wait
         * instruction, never the unmask. On every branch that unmasks
         * before its wait, read switch_in_waiting with the tick's interrupt
         * class masked and wait only if it is NULL: no schedule() can then
         * set it between the read and the wait, and WFI (and x86 sti;hlt)
         * wakes on the masked pending interrupt, taken at the unmask. The
         * branches that never unmask (WFE) are written only by this loop's
         * own yield(), so check-then-WFE is race-free there.
         *
         * The same masked check covers the cross-CPU wake SGI (#1396) on
         * SMP_NOTIFY_SGI builds: wait only if smp_idle_wake_seen() is
         * also false. Argument (all on this CPU unless stated):
         *  - A remote CPU queues the task under our rq_lock, releases it,
         *    issues DSB ISHST and sends the SGI (smp_notify_cpu); so once
         *    this CPU has taken the SGI, a later rq_lock acquire here
         *    observes the insert.
         *  - The SGI handler sets smp_wake_sgi_seen[cpu]; this loop clears
         *    it just before yield(). The cell is touched only by this CPU,
         *    and the read here is done with IRQs masked, so the handler
         *    cannot run between the read and the WFI.
         *  - SGI taken before the clear: that SGI's task was queued before
         *    the clear, so the schedule() in the yield() that follows sees
         *    it. SGI taken after the clear (IRQs unmasked: inside yield(),
         *    after its schedule() read the queue, or back at the loop top,
         *    the window RI_S0_IDLE_PRE_MASK widens): the flag is 1 at the
         *    masked check, the WFI is skipped and the next yield() sees
         *    the task. SGI not yet taken at the check: it is pending at
         *    the CPU interface or still in flight; pending ends the WFI at
         *    once, and in flight arrives later and ends it then.
         * Cost: an SGI taken while a task runs leaves the flag set, so the
         * next idle entry skips one WFI (one extra idle pass).
         * x86-64: the same check with cli / sti;hlt. There the IPI handler
         * calls schedule() itself and sets the flag only for a kick it
         * drops inside the switch window (smp_resched_ipi_dropped).
         *
         * The own run queue (#1558): a task this CPU queued for itself from
         * an interrupt handler sends no interrupt and sets no record
         * (smp_notify_cpu() skips the calling CPU). The tick reschedules
         * after such a wake, but not while preempt_disabled is set (the
         * switch window, the trampoline); other handlers never do. So wait
         * only if the queue is empty too (idle_may_wait):
         *  - Handlers are masked here, so every insert this CPU made is
         *    visible to the read and no new one can follow it before the
         *    wait.
         *  - A remote insert the read misses is announced after it by an
         *    interrupt (SGI, IPI) or SEV, as argued above. Where only SEV is
         *    sent and the CPU waits in WFI (smp.h), it still waits for the
         *    tick.
         *  - No busy loop: schedule() switches in the head whatever its
         *    affinity or the CPU's isolation, or finds its previous CPU has
         *    not released it and sets switch_in_waiting, which skipped the
         *    wait before this check existed. A head stolen or removed after
         *    the read costs one extra pass. */

        /* Unmask IRQ so timer interrupts can fire.
         * This must be inside the loop because context switch saves/restores
         * DAIF. When idle is preempted by the timer ISR, the saved DAIF has
         * IRQ masked (hardware masks IRQ on exception entry). On resume,
         * the restored DAIF keeps IRQ masked — so we must re-clear it here. */
#if defined(PLATFORM_X86_64)
        __asm__ volatile("cli" ::: "memory");
        waiting = idle_waiting(idle_cpu);
        if (idle_may_wait(idle_cpu, waiting)) {
            IDLE_WAIT(idle_cpu, "sti; hlt");    /* sti shadow covers hlt */
        } else {
            __asm__ volatile("sti" ::: "memory");
        }
#elif defined(PLATFORM_RASPI5) || defined(PLATFORM_JETSON_ORIN_NANO)
        /* Pi 5/Jetson idle loop. Which CPUs may WFI is a timer-IRQ
         * delivery question, keyed on the platform.
         *
         * With SECONDARY_PREEMPT: all CPUs unmask IRQs and WFI so
         * timer-driven preemption works on secondary CPUs too.
         * The ELR trampoline handles the switch_to-in-ISR problem.
         * smp_notify_cpu() wakes these WFIs with SGI_RESCHED (smp.h
         * SMP_NOTIFY_SGI, #1396); SEV would not end them.
         *
         * Without SECONDARY_PREEMPT: only CPU 0 takes timer IRQs in
         * idle. Secondary CPUs use WFE and rely on cooperative
         * cross-CPU dispatch (SEV).
         *
         * With PI5_FIQ_TIMER: also clear DAIF.F, for a timer PPI left
         * in Group 0 that would arrive as FIQ (masking F would keep the
         * line dead). On the shipped firmware the PPIs are Group 1 and
         * the tick is an IRQ (#1440). (daifclr #3 clears I+F.) */
#if defined(PI5_FIQ_TIMER)
        __asm__ volatile("msr daifset, #3" ::: "memory");
        __asm__ volatile("isb" ::: "memory");
        waiting = idle_waiting(idle_cpu);
        if (idle_may_wait(idle_cpu, waiting)) {
            IDLE_WAIT(idle_cpu, "wfi");
        }
        __asm__ volatile("msr daifclr, #3" ::: "memory");
        __asm__ volatile("isb" ::: "memory");
#elif defined(SECONDARY_PREEMPT) && \
      (!defined(PLATFORM_JETSON_ORIN_NANO) || defined(JETSON_HW_TICK))
        /* Pi 5 always (#742 landed the BL31 routing fix), or Jetson
         * when JETSON_HW_TICK=ON pairs with the patched BL31 from
         * tools/tfa-patches/0004-*. Both: per-CPU CNTHP fires Group
         * 1 NS IRQs at NS-EL2/VHE; daifclr unmasks I, WFI sleeps
         * until the next tick. The ELR trampoline handles the
         * switch_to-in-ISR problem on secondary CPUs. */
        __asm__ volatile("msr daifset, #2" ::: "memory");
        __asm__ volatile("isb" ::: "memory");
        waiting = idle_waiting(idle_cpu);
        if (idle_may_wait(idle_cpu, waiting)) {
            IDLE_WAIT(idle_cpu, "wfi");
        }
        __asm__ volatile("msr daifclr, #2" ::: "memory");
        __asm__ volatile("isb" ::: "memory");
#elif defined(PLATFORM_JETSON_ORIN_NANO)
        /* Jetson without JETSON_HW_TICK (stock BL31): hardware timer
         * IRQs do not deliver to EL1/EL2 because the GIC group/route
         * is owned by EL3 firmware — see "ARM64 Hardware Timer IRQs"
         * in kernel/CLAUDE.md. The Pi-5-equivalent SECONDARY_PREEMPT
         * branch above would WFI here and never wake — when shell is
         * the only ready task on CPU 0 and it calls task_sleep_ms,
         * the shell blocks, idle takes over, WFI hangs forever
         * waiting for an IRQ that never comes. Reproducer:
         * `lua-admin -e slm.sleep(500)` on the serial console after
         * a fresh boot (found on the former Jetson kexec boot). Telnet
         * "fixes" it because lwIP/net_pump activity yields on a secondary
         * CPU, and *that* yield triggers coop_preempt_maybe_tick →
         * scheduler_tick → task_wake_sleepers, which finds CPU 0's sleeper
         * and wakes it.
         *
         * Fix: on CPU 0, skip the wait entirely and fall through to
         * the post-loop yield(), which drives schedule() and fires
         * coop_preempt_maybe_tick. Secondary CPUs still WFE — they're
         * only wake-worthy when cross-CPU dispatch SEVs them, which
         * is fine. The cost is CPU 0 burns power instead of sleeping;
         * acceptable for stock-BL31 builds. The JETSON_HW_TICK build
         * path above is the long-term answer (#380 / PR with
         * tools/tfa-patches/0004-*). */
        waiting = idle_waiting(idle_cpu);     /* never unmasks: WFE branch */
        if (idle_cpu != 0 && idle_may_wait(idle_cpu, waiting)) {
            IDLE_WAIT(idle_cpu, "wfe");
        }
#else
        if (idle_cpu == 0) {
            __asm__ volatile("msr daifset, #2" ::: "memory");
            __asm__ volatile("isb" ::: "memory");
            waiting = idle_waiting(idle_cpu);
            if (idle_may_wait(idle_cpu, waiting)) {
                IDLE_WAIT(idle_cpu, "wfi");
            }
            __asm__ volatile("msr daifclr, #2" ::: "memory");
            __asm__ volatile("isb" ::: "memory");
        } else {
            waiting = idle_waiting(idle_cpu); /* never unmasks: WFE branch */
            if (idle_may_wait(idle_cpu, waiting)) {
                IDLE_WAIT(idle_cpu, "wfe");
            }
        }
#endif
#else
        __asm__ volatile("msr daifset, #2" ::: "memory");
        __asm__ volatile("isb" ::: "memory");
        waiting = idle_waiting(idle_cpu);
        if (idle_may_wait(idle_cpu, waiting)) {
            IDLE_WAIT(idle_cpu, "wfi");
        }
        __asm__ volatile("msr daifclr, #2" ::: "memory");
        __asm__ volatile("isb" ::: "memory");
#endif

        /* A task waits here for its previous CPU: poll its on_cpu word
         * (lock-free, bounded) before the schedule() that will pick it. */
        if (waiting) {
            idle_poll_waiting(waiting);
        }

        /* Clear the wake record before the schedule() that will look at
         * the queue (argument above): an SGI taken from here on sets it
         * again for the next masked check. */
        smp_idle_wake_clear(idle_cpu);

        /* Yield to check if other tasks are ready */
        yield();
    }
}

#ifdef CONFIG_AI_SCHEDULER
/* AI priority actions on (default) or placement-only (#1069). */
static volatile bool ai_priority_actions = true;

void sched_ai_set_priority_actions(bool enabled)
{
    ai_priority_actions = enabled;
}

bool sched_ai_priority_actions_enabled(void)
{
    return ai_priority_actions;
}

/*
 * One priority_adj step between the kernel's priority levels, matching
 * the training simulator's _adjust_priority (slm_sim/actions.py): find
 * the highest level <= current, then move one level down (lower) or up
 * (raise), clamped at IDLE and CRITICAL. Keep returns current as is.
 */
uint8_t sched_ai_step_priority(uint8_t current, uint8_t priority_adj)
{
    static const uint8_t levels[] = {
        TASK_PRIORITY_IDLE, TASK_PRIORITY_LOW, TASK_PRIORITY_NORMAL,
        TASK_PRIORITY_HIGH, TASK_PRIORITY_CRITICAL,
    };
    const int n = (int)(sizeof(levels) / sizeof(levels[0]));

    if (priority_adj != AI_PRIO_LOWER && priority_adj != AI_PRIO_RAISE) {
        return current;
    }
    int idx = 0;
    for (int i = 0; i < n; i++) {
        if (levels[i] <= current) {
            idx = i;
        }
    }
    if (priority_adj == AI_PRIO_LOWER) {
        idx = (idx > 0) ? idx - 1 : 0;
    } else {
        idx = (idx < n - 1) ? idx + 1 : n - 1;
    }
    return levels[idx];
}

static uint8_t effective_base_priority(struct task *task);

/*
 * Record an AI decision's priority on the task. Steps from the current
 * effective priority (which already carries any earlier AI level and
 * deadline boost), as the simulator does. A single-byte store: readers
 * recompute under rq_lock and see either the old or the new level.
 */
void sched_ai_apply_priority_action(struct task *task, uint8_t priority_adj)
{
    if (!task || !ai_priority_actions) {
        return;
    }
    /* While a task runs on a borrowed priority (#1103) its effective priority
     * says nothing about the task itself: stepping from it would leave the
     * borrowed level behind as the AI's choice after the mutex is released.
     * Record no new level. On the usual path scheduler_add_task has already
     * cleared the old one, so the task has no AI level until its next
     * placement after the inheritance ends. A floor at or below the task's
     * own base priority borrows nothing, so the decision goes ahead. */
    if (task->pi_priority > effective_base_priority(task)) {
        return;
    }
    task->ai_priority = sched_ai_step_priority(task->effective_priority,
                                               priority_adj);
}

/* Base priority for a recompute: the AI's level while one is set. */
static uint8_t effective_base_priority(struct task *task)
{
    if (ai_priority_actions && task->ai_priority != TASK_AI_PRIORITY_NONE) {
        return task->ai_priority;
    }
    return task->priority;
}
#else
static uint8_t effective_base_priority(struct task *task)
{
    return task->priority;
}
#endif /* CONFIG_AI_SCHEDULER */

/*
 * Store a recomputed effective priority, never below what the task has
 * inherited through a pi_mutex (#1103).
 */
static void set_effective_priority(struct task *task, uint8_t priority)
{
    task->effective_priority = (task->pi_priority > priority) ? task->pi_priority : priority;
}

/*
 * Update a task's effective priority based on deadline proximity.
 *
 * Called when adding a task to the run queue and during scheduler tick.
 * The effective_priority determines scheduling order. The base is the
 * task's priority, or the AI policy's last chosen level (#1069). A priority
 * inherited through a pi_mutex is a floor on the result (#1103).
 */
static void update_deadline_boost(struct task *task)
{
    struct sched_runtime_deadline_thresholds runtime_cfg;

    if (!task) {
        return;
    }

    if (task->deadline_ns == 0) {
        /* No deadline: the base priority, or the inherited floor if higher */
        set_effective_priority(task, effective_base_priority(task));
        return;
    }

    uint64_t now = slm_get_time_ns();
    uint8_t base = effective_base_priority(task);
    uint8_t boosted = base;
    sched_set_default_deadline_thresholds(&runtime_cfg);
#ifdef CONFIG_AI_SCHEDULER
    (void)sched_runtime_deadline_thresholds_snapshot(&runtime_cfg);
#endif

    if (now >= task->deadline_ns) {
        /* Deadline missed! Boost to critical to finish ASAP */
        boosted = TASK_PRIORITY_CRITICAL;
    } else {
        uint64_t remaining = task->deadline_ns - now;

        if (remaining < runtime_cfg.critical_ns) {
            /* < 10ms: boost to CRITICAL (7) */
            boosted = TASK_PRIORITY_CRITICAL;
        } else if (remaining < runtime_cfg.high_ns) {
            /* < 50ms: boost to HIGH (6). Never lowers: the base can
             * already be CRITICAL (an AI raise, #1069). */
            boosted = (base > TASK_PRIORITY_HIGH) ? base : TASK_PRIORITY_HIGH;
        } else if (remaining < runtime_cfg.boost_ns) {
            /* < 100ms: boost +1 (capped at max) */
            boosted = (base < TASK_PRIORITY_MAX) ? base + 1 : TASK_PRIORITY_MAX;
        }
        /* else: > 100ms remaining, no boost */
    }

    set_effective_priority(task, boosted);
}

void sched_refresh_effective_priority(struct task *task)
{
    update_deadline_boost(task);
}

/*
 * Initialize the scheduler (called on boot CPU).
 */

void scheduler_init(void)
{

    /* Initialize global state */
    sched.task_count = 0;
    sched.context_switches = 0;
    sched.timer_ticks = 0;
    sched.isolated_cores = 0;

    /* Initialize task table */
    extern void task_table_init(void);
    task_table_init();

    /* Initialize sleep queue (#319) */
    task_sleep_init();

    /* Secondary-CPU preemption state (Pi 5 only). No-op on other platforms. */
    preempt_init();
    /* #137: sanity-check CPU 0's MPIDR against the trampoline formula
     * before any secondary comes up. No-op when SECONDARY_PREEMPT is
     * undefined. */
    preempt_check_cpu_mpidr(0);

    /* Initialize per-CPU run queues with per-queue locks */
    for (uint32_t i = 0; i < MAX_CPUS; i++) {
        spin_init(SPINLOCK_AT(rq_lock, i));
        /* One lockdep class for every CPU's run-queue lock. */
        lockdep_set_class(SPINLOCK_AT(rq_lock, i), "rq_lock", 0);
        /* Whole struct, not field by field: the AI tick counters were
         * missed that way and started from leftover data (#1045). */
        sched_runqueue_clear(cpu_rq(i));
#if CONFIG_WORK_STEALING
        spin_init(SPINLOCK_AT(steal_deque_lock, i));
        lockdep_set_class(SPINLOCK_AT(steal_deque_lock, i), "steal_deque_lock", 0);
        steal_deque_init(&cpu_steal_deques[i]);
#endif
    }

    /* Create idle task for boot CPU (CPU 0) */
    cpu_rq(0)->idle_task = task_create("idle", idle_task_func, NULL);
    if (!cpu_rq(0)->idle_task) {
        panic("scheduler_init: failed to create idle task");
    }
    cpu_rq(0)->idle_task->state = TASK_READY;
    cpu_rq(0)->idle_task->cpu_affinity = 0;  /* Pinned to CPU 0 */
    cpu_rq(0)->idle_task->assigned_cpu = 0;
    cpu_rq(0)->idle_task->flags |= TASK_FLAG_IDLE;   /* permanent idle marker */

    /* Register built-in policy */
    sched_register_policy(&sched_policy_heuristic);

    /* Release: run queues, idle task and policy are visible to a
     * secondary that observes the flag with acquire. */
    __atomic_store_n(&sched.initialized, 1, __ATOMIC_RELEASE);

    /* Wake any secondary CPUs waiting for scheduler init */
#if !defined(PLATFORM_X86_64)
    __asm__ volatile("sev" ::: "memory");
#endif

    INFO("Scheduler initialized");
}

/*
 * Check if the scheduler has been initialized.
 */
int scheduler_is_initialized(void)
{
    return __atomic_load_n(&sched.initialized, __ATOMIC_ACQUIRE);
}

/*
 * Initialize scheduler for a secondary CPU.
 * Creates the idle task for this CPU.
 */
void scheduler_init_secondary(uint32_t cpu)
{
    if (cpu == 0 || cpu >= MAX_CPUS) {
        return;  /* CPU 0 uses scheduler_init(), invalid CPUs ignored */
    }

#if !defined(PLATFORM_X86_64)
    /* Debug: mark entry into scheduler_init_secondary via boot_flag */
    {
        extern volatile uint32_t cpu_boot_flag[];
        cpu_boot_flag[cpu] = 0x33;  /* Distinctive: entered scheduler_init_secondary */
    }
#endif

    /* Create idle task for this CPU */
    char idle_name[TASK_NAME_LEN];
    /* Simple integer to string for idle task name */
    idle_name[0] = 'i';
    idle_name[1] = 'd';
    idle_name[2] = 'l';
    idle_name[3] = 'e';
    idle_name[4] = '_';
    idle_name[5] = '0' + cpu;
    idle_name[6] = '\0';

    /* A CPU that was started again (cpu_supervisor.c) has its idle task from
     * its last life. Only this CPU ever runs or looks at it, so it can begin
     * again without a lock, and no restart costs a task slot. */
    struct task *idle = cpu_rq(cpu)->idle_task;
    if (idle != NULL) {
        task_restart(idle, idle_task_func);
    } else {
        /* Create task outside of lock (task_create may allocate memory) */
        idle = task_create(idle_name, idle_task_func, NULL);
    }
    if (!idle) {
        panic("scheduler_init_secondary: failed to create idle task for CPU %u", cpu);
    }

#if !defined(PLATFORM_X86_64)
    /* Debug: mark post-task_create via boot_flag */
    {
        extern volatile uint32_t cpu_boot_flag[];
        cpu_boot_flag[cpu] = 0x44;  /* Distinctive value to verify current binary */
    }
#endif

    /* Lock this CPU's queue to update idle task */
    irq_flags_t flags = rq_lock_irqsave(cpu);

    idle->state = TASK_READY;
    idle->cpu_affinity = cpu;  /* Pinned to this CPU */
    idle->assigned_cpu = cpu;
    idle->flags |= TASK_FLAG_IDLE;   /* permanent idle marker */
    cpu_rq(cpu)->idle_task = idle;

    rq_unlock_irqrestore(cpu, flags);

    /* Skip INFO print on secondary CPUs — uart_lock contention may hang */
    if (cpu == 0) {
        INFO("CPU %u: scheduler initialized", cpu);
    }
}

/*
 * Add a task to a specific CPU's run queue (internal, requires lock held).
 *
 * Tasks are inserted in priority order (highest effective_priority first).
 * Within the same priority, new tasks go after existing ones (FIFO).
 */
static void add_to_cpu_queue_locked(struct task *task, uint32_t cpu)
{
    struct cpu_runqueue *rq = cpu_rq(cpu);

    SLOT_TRACE(ST_ADD, task, cpu, __builtin_return_address(0), 0);
    task->assigned_cpu = cpu;

    /* Update effective priority based on deadline before insertion */
    update_deadline_boost(task);

    /* Find insertion point: insert before first task with LOWER priority */
    struct task *prev = NULL;
    struct task *curr = rq->head;

    while (curr && curr->effective_priority >= task->effective_priority) {
        prev = curr;
        curr = curr->next;
    }

    /* Insert task between prev and curr */
    task->next = curr;
    RQ_LINK_ORDER();

    if (prev) {
        prev->next = task;
    } else {
        /* New head (highest priority) */
        rq->head = task;
    }

    /* Update tail if inserting at end */
    if (!curr) {
        rq->tail = task;
    }

    rq->ready_count++;
    RACE_INJECT_POINT(RI_S3_ENQUEUE_LINKED);

    /* Queued now, so no longer in a mover's or waker's hands (#1241,
     * sched-1 S3 r3). Not before it is linked: if this CPU stops in between,
     * the mark is what finds the task (sched_settle_dead_cpu, #1883).
     * Release: a reader that sees 0 with acquire also sees
     * the assigned_cpu above (scheduler_terminate_task's owner test).
     *
     * Stored unconditionally, on purpose. Round 4 stored it only when the
     * flag was set (a plain load and a branch first), which keeps the
     * store-release off the bench context path but is correct only if the
     * thread that set the flag makes the enqueue, or one ordered after it
     * by an acquire. Measured on jetson-nano-2 (sched-1 S3 r5, 4 + 4
     * alternating boots, docs/evidence/sched1-s3-r5/): the conditional form
     * cost 7.17 ns per bench ipc same round trip (t -13.4) and saved
     * nothing measurable on bench context (0.67 ns, inside the boot
     * spread). The unconditional store needs no such invariant. */
    __atomic_store_n(&task->in_transit, 0, __ATOMIC_RELEASE);
}

/*
 * Remove a task from its CPU's run queue (internal, requires lock held).
 * Returns 1 if task was found and removed, 0 if not found.
 */
static int remove_from_cpu_queue_locked(struct task *task, uint32_t cpu)
{
    struct cpu_runqueue *rq = cpu_rq(cpu);
    struct task *prev = NULL;
    struct task *curr = rq->head;

    while (curr) {
        if (curr == task) {
            if (prev) {
                prev->next = curr->next;
            } else {
                rq->head = curr->next;
            }

            if (curr == rq->tail) {
                rq->tail = prev;
            }

            RQ_LINK_ORDER();
            task->next = NULL;
            rq->ready_count--;
            return 1;  /* Found and removed */
        }
        prev = curr;
        curr = curr->next;
    }
    return 0;  /* Not found */
}

/*
 * Queue a READY task on `cpu` (< cpu_count) and wake that CPU. The caller
 * has chosen a running CPU, or knows why not (scheduler_wake_task_on). False
 * if that queue is closed: the task is still in the caller's hands.
 */
static bool enqueue_task(struct task *task, uint32_t cpu)
{
    /* The caller's READY check is made before rq_lock; a READY task in a
     * waker's or mover's hands is not marked TERMINATED meanwhile because
     * in_transit is set (struct task, #1241). Test hook for that window. */
    RACE_INJECT_POINT(RI_S3_ENQUEUE_CHECKED);

    struct cpu_runqueue *rq = cpu_rq(cpu);
    (void)rq; /* Used by DEBUG_PRINT in debug builds */
    irq_flags_t flags = irq_save();
    if (!rq_lock_remote(cpu)) {
        irq_restore(flags);
        return false;
    }

    add_to_cpu_queue_locked(task, cpu);
    sched.task_count++;  /* Racy but acceptable for stats */

    DEBUG_PRINT("Added task '%s' to CPU %u run queue (ready=%u)",
                task->name, cpu, rq->ready_count);

    /* Under the lock: once it is released the target CPU may run the task
     * to its exit and reap the slot (#1396), so the name and id are read
     * here, not next to the notify below. */
    SMP_WAKE_TRACE(cpu, task, SMP_WAKE_SITE_ADD);

    rq_unlock_irqrestore(cpu, flags);

#if CONFIG_WORK_STEALING
    /*
     * Work-stealing: publish unpinned tasks to this CPU's steal deque so
     * other CPUs can pull them. Pinned tasks (cpu_affinity != ANY) stay
     * on their target CPU. Push failures (deque full) are non-fatal —
     * the task still runs on its owner, just not stealable. Idle tasks
     * are never stealable.
     *
     * Serialized by steal_deque_lock[cpu] (cacheable, real exclusive
     * monitors on every platform). The embedded lock inside the
     * deque is a no-op on Jetson.
     */
    if (task->cpu_affinity == CPU_AFFINITY_ANY &&
        task != cpu_rq(cpu)->idle_task) {
        irq_flags_t sd_flags = irq_save();
        int rc = 0;
        if (remote_lock(SPINLOCK_AT(steal_deque_lock, cpu), cpu)) {
            rc = steal_deque_push(&cpu_steal_deques[cpu], task);
            if (rc == 0) {
                /* #1203 trace: written under steal_deque_lock[cpu]. */
                steal_trace_dq[cpu].pushes++;
                steal_trace_dq[cpu].last_push = timer_get_count();
                steal_trace_dq[cpu].push_run = steal_trace_run;
            }
            spin_unlock(SPINLOCK_AT(steal_deque_lock, cpu));
        }
        irq_restore(sd_flags);
        if (rc < 0) {
            sched_diag[cpu].steal_push_full++;
        }
    }
#endif

    /* Wake the target CPU if it's parked. Platform backend (smp.h):
     *   ARM64  — SGI_RESCHED on WFI-idle builds (ends WFI, #1396),
     *            SEV on WFE-idle builds (releases WFE).
     *   x86-64 — LAPIC IPI RESCHED_VECTOR (wakes HLT, invokes schedule()).
     * Cheap no-op when cpu == cpu_id(). */
    smp_notify_cpu(cpu);
    return true;
}

/*
 * End a task that no queue takes: it is pinned to a CPU that is off for good.
 * It is READY in the caller's hands with in_transit set, so nobody else marks
 * it or frees its slot meanwhile. The flag stays set: once the state is
 * TERMINATED the slot can have a new task, and nobody reads the flag of an
 * ended one. The caller has read what it needs of the task before.
 */
static void end_unqueueable(struct task *task)
{
    task->slot_fate = __atomic_load_n(&task->pi_mutexes_held, __ATOMIC_RELAXED) != 0
                          ? TASK_SLOT_LOST : TASK_SLOT_ORPHAN;
    __atomic_store_n(&task->state, TASK_TERMINATED, __ATOMIC_RELEASE);
}

void sched_end_refused_task(struct task *task)
{
    char name[TASK_NAME_LEN];
    memcpy(name, task->name, sizeof(name));
    const uint32_t id = task->id;
    const uint32_t cpu = task->cpu_affinity;
    end_unqueueable(task);
    WARN("sched: task '%s' (id %u) ended: it is pinned to CPU %u, which is off "
         "for good", name, id, cpu);
}

/* `cpu` if it is running, else one the heuristic picks, which looks at
 * running CPUs only. For unpinned tasks: a policy may name a CPU that is not
 * running (the AI models do not know which are) or one out of range. */
static uint32_t running_cpu_for(struct task *task, uint32_t cpu)
{
    return cpu_is_online(cpu) ? cpu : sched_policy_heuristic.assign_cpu(task);
}

int scheduler_add_task_to_cpu(struct task *task, uint32_t cpu)
{
    if (!task || task->state != TASK_READY) {
        return -1;
    }
    if (!cpu_is_online(cpu) || !enqueue_task(task, cpu)) {
        WARN("sched: task '%s' (id %u) not started: CPU %u is not running",
             task->name, task->id, cpu);
        return -1;
    }
    return 0;
}

bool sched_try_wake_task_on(struct task *task, uint32_t cpu)
{
    if (!task || task->state != TASK_READY || cpu >= cpu_count) {
        return true;
    }
    if (task->cpu_affinity == CPU_AFFINITY_ANY) {
        /* A queue that is closed belongs to a CPU that has stopped, so the
         * next choice is another CPU. This CPU's queue takes the task if that
         * ever fails. */
        for (uint32_t tries = 0; tries < MAX_CPUS; tries++) {
            cpu = running_cpu_for(task, cpu);
            if (enqueue_task(task, cpu)) {
                return true;
            }
        }
        cpu = cpu_id();
    }
    return enqueue_task(task, cpu);
}

void scheduler_wake_task_on(struct task *task, uint32_t cpu)
{
    if (!sched_try_wake_task_on(task, cpu)) {
        sched_end_refused_task(task);
    }
}

/*
 * Proactive load-balancing helper (plan §S5).
 *
 * Scans every running non-isolated CPU's `ready_count` and returns the CPU
 * with the smallest count. Ties broken by lower CPU id. The read
 * is racy — another CPU's `add_to_cpu_queue_locked` may be in
 * flight — but the caller's `enqueue_task` locks the
 * final target's rq, so a stale read only costs a slightly-imperfect
 * placement.
 *
 * Also computes and returns the sum of `ready_count` across the
 * same non-isolated set so the caller can decide whether the
 * policy-chosen target is "meaningfully overloaded" relative to
 * the average.
 *
 * Isolated CPUs are excluded on both sides — the override must not
 * redirect a task onto a core the admin told the scheduler to keep
 * exclusive. If every CPU is isolated, returns `fallback`.
 */
static uint32_t least_loaded_cpu(uint32_t fallback, uint32_t *out_sum,
                                 uint32_t *out_count)
{
    uint32_t best_cpu = fallback;
    uint32_t best_ready = UINT32_MAX;
    uint32_t sum = 0;
    uint32_t n = 0;
    for (uint32_t c = 0; c < cpu_count; c++) {
        if ((sched.isolated_cores & (1U << c)) || !cpu_is_online(c)) {
            continue;
        }
        uint32_t r = cpu_rq(c)->ready_count;
        sum += r;
        n++;
        if (r < best_ready) {
            best_ready = r;
            best_cpu = c;
        }
    }
    if (out_sum) {
        *out_sum = sum;
    }
    if (out_count) {
        *out_count = n;
    }
    return best_cpu;
}

static void sched_balance_config_defaults(
    struct sched_runtime_balance_config *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->feature_version = SCHED_MODEL_FEATURE_VERSION_V1;
    cfg->action_version = SCHED_MODEL_ACTION_VERSION_V1;
    cfg->enabled = SCHED_BALANCE_DEFAULT_ENABLED;
    cfg->min_target_ready = SCHED_BALANCE_DEFAULT_MIN_TARGET_READY;
    cfg->min_active_cpus = SCHED_BALANCE_DEFAULT_MIN_ACTIVE_CPUS;
    cfg->imbalance_num = SCHED_BALANCE_DEFAULT_IMBALANCE_NUM;
    cfg->imbalance_den = SCHED_BALANCE_DEFAULT_IMBALANCE_DEN;
}

/*
 * Choose the CPU for a task that is about to be queued, by affinity or
 * policy, and start its placement record.
 *
 * Tasks with explicit CPU affinity are placed on that CPU directly, running
 * or not: the callers differ in what they do then.
 * Tasks with CPU_AFFINITY_ANY are assigned by the active scheduling
 * policy, then passed through a proactive load-balance override
 * (plan §S5): if the policy's target queue is ≥1.5× the average
 * load across all CPUs AND a strictly-less-loaded CPU exists, the
 * task is redirected there. This complements work-stealing — the
 * tick-driven rebalancer and idle-CPU steals fix imbalance that has
 * already happened; this avoids creating imbalance in the first
 * place on bursty workloads like `bench stealing`.
 */
static uint32_t place_task(struct task *task)
{
#ifdef CONFIG_AI_SCHEDULER
    task->arrival_time_ns = slm_get_time_ns();
    /* -1 signals "no AI decision recorded yet" (#211). */
    task->last_ai_action = -1;
    /* Each placement is a fresh decision: an AI policy sets a new level
     * in assign_cpu below; any other policy leaves none (#1069). */
    task->ai_priority = TASK_AI_PRIORITY_NONE;
#endif

    uint32_t target_cpu;

    if (task->cpu_affinity != CPU_AFFINITY_ANY) {
        target_cpu = task->cpu_affinity;
    } else {
        target_cpu = active_policy->assign_cpu(task);

#ifdef CONFIG_AI_SCHEDULER
        /* Record the policy's decision before the running-CPU check and
         * the S5 override below potentially modify it — the trace is
         * meant for training the policy that just made the choice, not
         * the post-override target. The S5 outcome is recoverable from
         * later events anyway (the next decision's state vector
         * reflects the override). */
        sched_trace_ai_record_decision(task, active_policy->name, target_cpu);
#endif
        target_cpu = running_cpu_for(task, target_cpu);

        /* S5 proactive load-balance override. Only for unpinned tasks,
         * never to isolated CPUs, never when the target is lightly
         * loaded, and only if we actually have somewhere better to
         * put it. The policy is authoritative for the first placement;
         * S5 only intervenes when the target is meaningfully more
         * loaded than the average across the non-isolated set. */
#ifdef CONFIG_AI_SCHEDULER
        struct sched_runtime_balance_config runtime_cfg;
        const struct sched_runtime_balance_config *active_cfg = NULL;
        sched_runtime_token_t cfg_token = 0;

        sched_balance_config_defaults(&runtime_cfg);
        if (sched_runtime_balance_config_acquire(&active_cfg, &cfg_token)) {
            runtime_cfg = *active_cfg;
            sched_runtime_balance_config_release(cfg_token);
        }
#else
        struct sched_runtime_balance_config runtime_cfg;
        sched_balance_config_defaults(&runtime_cfg);
#endif

        if (cpu_count > 1 && target_cpu < cpu_count &&
            runtime_cfg.enabled != 0 &&
            !(sched.isolated_cores & (1U << target_cpu))) {
            uint32_t target_ready = cpu_rq(target_cpu)->ready_count;
            /* Don't override on lightly-loaded systems — single-digit
             * ready counts are exactly where the policy's warmth
             * heuristics (cache affinity, deadline boost) pay off.
             * Threshold of 2 guarantees we only act after the target
             * actually starts building a backlog. */
            if (target_ready >= runtime_cfg.min_target_ready) {
                uint32_t sum = 0;
                uint32_t active = 0;
                uint32_t idle = least_loaded_cpu(target_cpu, &sum, &active);
                if (active >= runtime_cfg.min_active_cpus && idle != target_cpu) {
                    uint32_t idle_ready = cpu_rq(idle)->ready_count;
                    /* Predicate: target_ready > (sum / active) * 1.5.
                     * Integer form: 2 * target_ready * active > 3 * sum. */
                    if (idle_ready < target_ready &&
                        (uint64_t)runtime_cfg.imbalance_den * target_ready * active >
                            (uint64_t)runtime_cfg.imbalance_num * sum) {
                        target_cpu = idle;
                    }
                }
            }
        }
    }

    return target_cpu;
}

int scheduler_add_task(struct task *task)
{
    if (!task || task->state != TASK_READY) {
        return -1;
    }
    int rc = scheduler_add_task_to_cpu(task, place_task(task));
    /* The CPU stopped after it was chosen. An unpinned task goes elsewhere. */
    for (uint32_t tries = 0; rc != 0 && task->cpu_affinity == CPU_AFFINITY_ANY &&
                             tries < MAX_CPUS; tries++) {
        rc = scheduler_add_task_to_cpu(task, place_task(task));
    }
    return rc;
}

void scheduler_wake_task(struct task *task)
{
    if (!task || task->state != TASK_READY) {
        return;
    }
    scheduler_wake_task_on(task, place_task(task));
}

/*
 * Remove a task from the run queue.
 *
 * Snapshot/lock/recheck mirrors sched_migrate_task: a work-stealing thief
 * on another CPU can update task->assigned_cpu between our unlocked read
 * and the rq_lock acquire. If we just trusted the first read, we'd take
 * the wrong CPU's rq_lock, remove_from_cpu_queue_locked would return 0
 * silently, and the task would stay queued on its new owner.
 */
void scheduler_remove_task(struct task *task)
{
    if (!task) {
        return;
    }

    /* Bounded retry: each successful steal/migrate moves the task at most
     * once per scheduling cycle, so a small cap is plenty. */
    for (int attempts = 0; attempts < 8; attempts++) {
        uint32_t cpu = task->assigned_cpu;
        if (cpu >= cpu_count) {
            return;  /* Defensive: corrupt assigned_cpu — bail. */
        }
        struct cpu_runqueue *rq __attribute__((unused)) = cpu_rq(cpu);
        irq_flags_t flags = irq_save();
        if (!rq_lock_remote(cpu)) {
            irq_restore(flags);
            return;     /* nobody uses that queue any more */
        }

        if (task->assigned_cpu != cpu) {
            /* Moved between read and lock; release and try again. */
            rq_unlock_irqrestore(cpu, flags);
            continue;
        }

        if (remove_from_cpu_queue_locked(task, cpu)) {
            sched.task_count--;  /* Racy but acceptable for stats */
            DEBUG_PRINT("Removed task '%s' from CPU %u run queue (ready=%u)",
                        task->name, cpu, rq->ready_count);
        }

        rq_unlock_irqrestore(cpu, flags);
        return;
    }

    /* Retry budget exhausted — assigned_cpu changed 8 times in our window,
     * which should be effectively impossible. Log loudly so the dequeue
     * miss is visible if it ever happens. */
    WARN("scheduler_remove_task: gave up after 8 retries on task '%s'",
         task->name);
}

/*
 * Recompute a queued task's priority and move it if the queue order no longer
 * holds. Keeps its place otherwise, so a change that doesn't affect the order
 * (say a floor below its priority) can't send it behind its peers. Returns
 * true if it moved; false also if the task isn't in this queue.
 */
static bool reposition_locked(struct task *task, uint32_t cpu)
{
    struct task *prev = NULL;
    struct task *curr = cpu_rq(cpu)->head;

    while (curr && curr != task) {
        prev = curr;
        curr = curr->next;
    }
    if (!curr) {
        return false;
    }

    update_deadline_boost(task);
    if ((!prev || prev->effective_priority >= task->effective_priority) &&
        (!task->next || task->next->effective_priority <= task->effective_priority)) {
        return false;
    }

    (void)remove_from_cpu_queue_locked(task, cpu);
    add_to_cpu_queue_locked(task, cpu);
    return true;
}

/*
 * Move a queued task to the position its current priority calls for. The
 * run queue is ordered at insertion, so raising the priority of a task that
 * is already queued does not by itself let it run any sooner. A task that
 * is running, blocked or in another CPU's hands is left alone: it picks the
 * priority up at its next insertion.
 */
void sched_reposition_task(struct task *task)
{
    if (!task) {
        return;
    }

    for (int attempts = 0; attempts < 8; attempts++) {
        uint32_t cpu = task->assigned_cpu;
        if (cpu >= cpu_count) {
            return;  /* Defensive: corrupt assigned_cpu — bail. */
        }
        irq_flags_t flags = irq_save();
        if (!rq_lock_remote(cpu)) {
            irq_restore(flags);
            return;
        }

        if (task->assigned_cpu != cpu) {
            /* Moved between read and lock; release and try again. */
            rq_unlock_irqrestore(cpu, flags);
            continue;
        }

        bool moved = reposition_locked(task, cpu);
        if (moved) {
            /* Under the lock, as in scheduler_add_task_to_cpu. */
            SMP_WAKE_TRACE(cpu, task, SMP_WAKE_SITE_REPOSITION);
        }
        rq_unlock_irqrestore(cpu, flags);
        if (moved) {
            smp_notify_cpu(cpu);
        }
        return;
    }

    WARN("sched_reposition_task: gave up after 8 retries on task '%s'",
         task->name);
}

#if CONFIG_WORK_STEALING
/* Take an ended task out of the steal deque of `cpu`. If that CPU died with
 * the deque's lock, no thief gets at the entry either. IRQs masked. */
static void drop_steal_entry(struct task *task, uint32_t cpu)
{
    if (remote_lock(SPINLOCK_AT(steal_deque_lock, cpu), cpu)) {
        steal_deque_remove(&cpu_steal_deques[cpu], task);
        spin_unlock(SPINLOCK_AT(steal_deque_lock, cpu));
    }
}
#endif

/*
 * terminate_on_rq_locked() for a task whose assigned_cpu names a closed queue,
 * without that queue's lock. Only two cases are certain, all else is 1:
 *  - RUNNING, and on_cpu names the CPU, which does not run: it stays there
 *    until sched_settle_dead_cpu(), and nobody else touches its state;
 *  - READY on no queue, held by the caller (`owner_ok`). Only a settled queue
 *    is known to be empty; on an abandoned one the task may be linked, and its
 *    slot must not be reused while the list is still to be followed.
 */
static int terminate_on_closed_rq(struct task *task, uint32_t cpu, bool owner_ok)
{
    const bool settled = __atomic_load_n(&cpu_rq(cpu)->closed, __ATOMIC_ACQUIRE) ==
                         RQ_SETTLED;
    task_state_t st = __atomic_load_n(&task->state, __ATOMIC_ACQUIRE);
    if (st == TASK_TERMINATED || st == TASK_DESTROYED) {
        return 0;
    }
    bool sure = false;
    if (st == TASK_RUNNING) {
        sure = __atomic_load_n(&task->on_cpu, __ATOMIC_ACQUIRE) == cpu + 1u &&
               !cpu_is_online(cpu);
    } else if (st == TASK_READY) {
        /* The order of the reads is explained at terminate_on_rq_locked(). */
        sure = settled && owner_ok &&
               __atomic_load_n(&task->in_transit, __ATOMIC_ACQUIRE) == 0 &&
               task->assigned_cpu == cpu;
    }
    return sure && __atomic_compare_exchange_n(&task->state, &st, TASK_TERMINATED,
                                               false, __ATOMIC_ACQ_REL,
                                               __ATOMIC_ACQUIRE) ? 0 : 1;
}

/*
 * One attempt to take a READY or RUNNING task off the run queues and mark
 * it TERMINATED (#1147, #1241). Called with task->wait_lock held through
 * task_wait_lock_inspect() (IRQs masked). Under rq_lock[assigned_cpu]
 * (snapshot/lock/recheck):
 *  - READY and on that queue: dequeue and mark TERMINATED;
 *  - READY on no queue with in_transit set: a steal, a rebalance or a wake
 *    holds it between its dequeue (or BLOCKED -> READY) and its enqueue.
 *    Nothing is written: that enqueue does not look at the state, so a
 *    TERMINATED store here would let it link a TERMINATED task (critic r2
 *    defect 1). Return 1; the caller retries until the task is queued;
 *  - READY on no queue with in_transit clear: removed by
 *    scheduler_remove_task or never queued, so held by the caller. With
 *    `owner_ok` (scheduler_terminate_task) mark it TERMINATED; without
 *    (task_kill, which must not reclaim a slot its creator is about to
 *    queue) return 1. in_transit is read with acquire and assigned_cpu
 *    re-checked after it: add_to_cpu_queue_locked writes assigned_cpu and
 *    then clears in_transit with release, so a 0 here with an unchanged
 *    assigned_cpu means the task was never queued elsewhere since the
 *    remove above failed under this lock;
 *  - RUNNING: compare-and-swap to TERMINATED. Its CPU re-queues a RUNNING
 *    current only under this same rq_lock (a running task's assigned_cpu
 *    names its CPU: set when it was queued there; sched_migrate_task
 *    refuses a RUNNING task), so it sees TERMINATED at its next schedule()
 *    and switches away for good. The swap fails only if the task blocked
 *    meanwhile (task_block_begin, which takes no wait_lock): return 1, the
 *    caller re-reads BLOCKED and detaches it from its wait.
 * If that queue is closed (rq_lock_remote), see terminate_on_closed_rq().
 * Returns 0 when the task is TERMINATED and on no run queue (its steal-deque
 * entry dropped), 1 to retry, -1 for a corrupt assigned_cpu.
 */
static int terminate_on_rq_locked(struct task *task, bool owner_ok)
{
    int rc = 1;
    uint32_t cpu = 0;
    for (int attempts = 0; attempts < 8; attempts++) {
        cpu = task->assigned_cpu;
        if (cpu >= cpu_count) {
            return -1;
        }
        if (!rq_lock_remote(cpu)) {
            rc = terminate_on_closed_rq(task, cpu, owner_ok);
            break;
        }
        if (task->assigned_cpu != cpu) {
            rq_unlock_masked(cpu);
            continue;
        }
        task_state_t st = __atomic_load_n(&task->state, __ATOMIC_ACQUIRE);
        if (st == TASK_READY) {
            if (remove_from_cpu_queue_locked(task, cpu)) {
                task->state = TASK_TERMINATED;
                sched.task_count--;
                rc = 0;
            } else if (owner_ok &&
                       __atomic_load_n(&task->in_transit, __ATOMIC_ACQUIRE) == 0 &&
                       task->assigned_cpu == cpu) {
                task->state = TASK_TERMINATED;
                rc = 0;
            }
        } else if (st == TASK_RUNNING) {
            task_state_t expect = TASK_RUNNING;
            if (__atomic_compare_exchange_n(&task->state, &expect,
                                            TASK_TERMINATED, false,
                                            __ATOMIC_ACQ_REL,
                                            __ATOMIC_ACQUIRE)) {
                rc = 0;
            }
        } else if (st == TASK_TERMINATED || st == TASK_DESTROYED) {
            rc = 0;
        }
        SLOT_TRACE(ST_TERMINATE, task, cpu, rc == 0, owner_ok ? 0 : 1);
        rq_unlock_masked(cpu);
        break;
    }
#if CONFIG_WORK_STEALING
    if (rc == 0) {
        /* Clear the task's pointer from its owner's steal deque so a thief
         * doesn't grab a stale entry that later refers to a recycled task
         * slot (ABA race). See docs/archive/plans/jetson-capstone-execution-plan.md
         * S1 for the panic that surfaced this. */
        drop_steal_entry(task, cpu);
    }
#endif
    return rc;
}

/*
 * Mark a task TERMINATED and take it off its run queue or wait (task_exit
 * for the caller itself; the force-terminate of an unfinished task in
 * bench_kernel.c / workloads.c and the tests for another task).
 *
 * The decision is task_kill's, without its generation check, its pi_mutex
 * holder refusal (#1500) and its reclaim, under task->wait_lock taken
 * through task_wait_lock_inspect():
 *  - BLOCKED: detached from its wait (TERMINATED under the wait's lock), so
 *    no later wake stores READY over the slot the caller destroys (#1147);
 *  - READY or RUNNING: terminate_on_rq_locked; a READY task in a mover's or
 *    waker's hands (in_transit) is retried until it is queued, never
 *    marked TERMINATED in transit (critic r2 defect 1).
 * Retried for up to 1 s (the wait's lock busy, the task in transit). If it
 * does not settle, or the task is BLOCKED but not linked where wait_kind
 * says, it is left exactly as it is (not TERMINATED, so task_destroy
 * refuses the slot and the leak is visible) and a WARN is printed after the
 * locks are released (critic r2 defect 2: the old fallback marked a
 * still-linked BLOCKED task TERMINATED, re-creating #1147).
 */
void scheduler_terminate_task(struct task *task)
{
    if (!task) {
        return;
    }

    /* Idle-task guard (#200/#606 investigation, 2026-05-02 / 03).
     * Refuse to mark an idle task TERMINATED — idle is perpetual,
     * and the scheduler dispatch panic captured on the pre-PR-598
     * baseline fired with `current = idle_2 AND state = TERMINATED`.
     * Uses the O(1) flag-bit predicate `is_idle_task()` (Linux
     * PF_IDLE pattern) — replaces an earlier loop-over-cpu_rq
     * pointer comparison. */
    if (is_idle_task(task)) {
        panic("scheduler_terminate_task: refusing to terminate idle task "
              "(task='%s', cpu_affinity=%u)", task->name, task->cpu_affinity);
    }

    uint64_t t0 = timer_get_count();
    uint64_t limit = timer_get_frequency();
    uint32_t backoff = TASK_INSPECT_BACKOFF_MIN;
    for (;;) {
        irq_flags_t wflags;
        if (!task_wait_lock_try_inspect(task, &wflags)) {
            /* Another inspector, or one that died with its CPU. */
            if (timer_get_count() - t0 > limit) {
                WARN("scheduler_terminate_task: task '%s' (id=%u): its wait "
                     "lock was held for 1 s; left as it is", task->name, task->id);
                return;
            }
            task_inspect_backoff(&backoff);
            continue;
        }
        task_state_t st = __atomic_load_n(&task->state, __ATOMIC_ACQUIRE);
        if (st == TASK_TERMINATED || st == TASK_DESTROYED) {
            task_wait_unlock(task, wflags);
            return;
        }
        int detach = TASK_DETACH_DONE;
        uint8_t kind = task->wait_kind;
        uint32_t cpu = task->assigned_cpu;   /* steal-deque cleanup only */
        (void)cpu;
        int rc;
        if (st == TASK_BLOCKED) {
            detach = task_detach_wait_locked(task);
            rc = detach == TASK_DETACH_DONE ? 0 : 1;
#if CONFIG_WORK_STEALING
            if (rc == 0 && cpu < cpu_count) {
                /* As terminate_on_rq_locked: drop a stale deque entry. */
                drop_steal_entry(task, cpu);
            }
#endif
        } else {
            rc = terminate_on_rq_locked(task, true);
        }
        task_wait_unlock(task, wflags);
        if (rc == 0) {
            return;
        }
        if (rc < 0 || detach == TASK_DETACH_INCONSISTENT) {
            WARN("scheduler_terminate_task: task '%s' (id=%u, state=%d) %s; "
                 "left as it is, task_destroy will refuse the slot",
                 task->name, task->id, (int)st,
                 rc < 0 ? "has a corrupt assigned_cpu"
                        : "is BLOCKED but not linked in its wait");
            return;
        }
        if (timer_get_count() - t0 > limit) {
            WARN("scheduler_terminate_task: task '%s' (id=%u) did not settle in "
                 "1 s (state=%d, wait kind %u, %s); left as it is, task_destroy "
                 "will refuse the slot", task->name, task->id,
                 (int)task->state, (unsigned)kind,
                 detach == TASK_DETACH_BUSY ? "wait lock busy" : "in transit");
            return;
        }
        /* Give a waker polling wait_lock (task_wait_quiesce) the word for
         * a growing interval before relocking. */
        task_inspect_backoff(&backoff);
    }
}

#if defined(CONFIG_SWO_DIAG)
static void swo_diag_migrate_running(struct task *task, uint32_t target_cpu);
#endif

/*
 * Migrate a task to a different CPU.
 *
 * Locks both source and target queues in CPU ID order to prevent deadlock.
 */
/* sched_migrate_task's body. *unqueued (when not NULL) is set when rc is 1
 * because the task is READY on no queue and in nobody's transit: its creator
 * or owner holds it and has not queued it yet (in_transit clear, read with
 * acquire under rq_lock[old_cpu], and assigned_cpu still old_cpu). Its
 * owner's enqueue places it by cpu_affinity, so sched_set_task_affinity
 * need not wait for it. */
static int migrate_task(struct task *task, uint32_t target_cpu, bool *unqueued)
{
    if (!task || !cpu_is_online(target_cpu)) {
        return -1;
    }

    /* Cannot migrate running tasks */
    if (task->state == TASK_RUNNING) {
#if defined(CONFIG_SWO_DIAG)
        swo_diag_migrate_running(task, target_cpu);
#else
        WARN("Cannot migrate running task '%s'", task->name);
#endif
        return -1;
    }

    /* Check affinity constraint */
    if (task->cpu_affinity != CPU_AFFINITY_ANY &&
        task->cpu_affinity != target_cpu) {
        WARN("Cannot migrate task '%s' - affinity constraint", task->name);
        return -1;
    }

    /*
     * Locking (#1241). task->assigned_cpu of a task queued READY must name
     * the queue that holds it: scheduler_remove_task, scheduler_terminate_task,
     * sched_reposition_task and scheduler_kill_task lock
     * rq_lock[assigned_cpu] and trust a match under it. The one writer of a
     * READY task's assigned_cpu is add_to_cpu_queue_locked, under the
     * destination's rq_lock as it links the task in. This function used to
     * write it in two places without the lock of the queue the task was on:
     *
     *  1. READY but not on old_cpu's queue: it wrote target_cpu while the
     *     task sat on a third CPU's queue, so a later remove/terminate locked
     *     target_cpu, found nothing and left the task queued (a TERMINATED
     *     one panics pick_next_task).
     *
     *     The argument now rests on the remove result alone. Holding
     *     rq_lock[old_cpu], remove_from_cpu_queue_locked(task, old_cpu)
     *     succeeds only if old_cpu's queue holds the task; then nobody else
     *     can be moving it (a mover first takes it off a queue under that
     *     queue's lock), the task is unlinked here and linked into
     *     target_cpu's queue by add_to_cpu_queue_locked, which writes
     *     assigned_cpu. If the remove fails, the task is either on another
     *     queue (whose enqueue already wrote assigned_cpu) or in a mover's
     *     hands between its dequeue and its enqueue (sched_try_steal and
     *     sched_rebalance drop rq_lock[old] after the dequeue and enqueue
     *     later, so assigned_cpu can still read old_cpu here): either way
     *     this function writes nothing and returns 1 (not moved), and the
     *     task's own enqueue sets assigned_cpu. A matching assigned_cpu
     *     under the lock therefore does not prove the task is on old_cpu's
     *     queue; only the remove result does.
     *
     *     The re-check of assigned_cpu under the locks is not what keeps
     *     the field right; it makes the migration follow a task that a
     *     mover not taking wait_lock (a steal, a rebalance) has already
     *     queued elsewhere: the next attempt locks the queue it is on now
     *     and moves it from there instead of returning "not moved"
     *     (test_migrate_follows_unlocked_mover).
     *  2. Not READY: it wrote the hint for a task that might, at that moment,
     *     be woken (BLOCKED -> READY) and queued on any CPU by a waker holding
     *     neither lock, or be RUNNING on old_cpu. Now task->wait_lock is held
     *     around the whole locked section, taken through
     *     task_wait_lock_inspect(): every BLOCKED -> READY transition
     *     (task_wake_locked, pi_mutex hand-off) stores READY and then waits
     *     until wait_lock is free before the task is queued
     *     (task_wait_quiesce). So if the state read below is BLOCKED, the
     *     waker has not passed that wait, its enqueue (which writes
     *     assigned_cpu under the destination's rq_lock) comes after this
     *     hint write and overrides it, and the hint can never be left on a
     *     queued task (test_migrate_blocked_hint_vs_wake); if it reads READY
     *     the task is in transit (case 1). A task found RUNNING is refused
     *     (rc -1) instead of getting a placement hint that no longer names
     *     its CPU; it may block right after, which changes nothing here.
     *
     * Order: wait_lock -> rq_lock (old, target in CPU id order), as in
     * task_kill. Nothing takes wait_lock under an rq_lock.
     */
    irq_flags_t flags = task_wait_lock_inspect(task);
    int rc = -1;
    bool moved = false;
    bool settled = false;

    for (int attempts = 0; attempts < 8 && !settled; attempts++) {
        uint32_t old_cpu = task->assigned_cpu;
        RACE_INJECT_POINT(RI_S3_MIGRATE_SNAPSHOT);

        if (old_cpu >= cpu_count) {
            settled = true;             /* Defensive: corrupt assigned_cpu. */
            break;
        }
        if (old_cpu == target_cpu) {
            /* Already on the target CPU, unless the task is READY in a
             * mover's or waker's hands with assigned_cpu still naming the
             * CPU it left (in_transit): then it was not moved (rc 1), as
             * in case 1 below. */
            if (!rq_lock_remote(old_cpu)) {
                settled = true;         /* a dead CPU's: rc -1 */
                break;
            }
            /* in_transit first, then assigned_cpu: a mover landing the task
             * on another CPU writes assigned_cpu under that CPU's lock (not
             * this one) and then clears in_transit with release, so a clear
             * flag read here with acquire guarantees the re-read below sees
             * the new CPU. In the other order the landing could fall
             * between the two reads: "unchanged, not in transit", rc 0 for
             * a task left on the mover's CPU
             * (test_migrate_same_cpu_vs_landing). */
            bool transit =
                __atomic_load_n(&task->state, __ATOMIC_ACQUIRE) == TASK_READY &&
                __atomic_load_n(&task->in_transit, __ATOMIC_ACQUIRE) != 0;
            RACE_INJECT_POINT(RI_S3_MIGRATE_SAMECPU);
            bool changed =
                __atomic_load_n(&task->assigned_cpu, __ATOMIC_RELAXED) != old_cpu;
            rq_unlock_masked(old_cpu);
            if (changed) {
                continue;
            }
            rc = transit ? 1 : 0;
            settled = true;
            break;
        }

        /*
         * Lock both queues in CPU ID order to prevent deadlock. The second
         * rq_lock is the same lockdep class as the first, taken in that fixed
         * order, so it is marked as a deliberate nesting. IRQs are already
         * masked by the wait_lock acquire. A closed queue neither gives nor
         * takes a task (rc -1).
         */
        uint32_t first = old_cpu < target_cpu ? old_cpu : target_cpu;
        uint32_t second = old_cpu < target_cpu ? target_cpu : old_cpu;
        if (!rq_lock_remote(first)) {
            settled = true;
            break;
        }
        if (!rq_lock_remote_nested(second)) {
            rq_unlock_masked(first);
            settled = true;
            break;
        }

        if (task->assigned_cpu != old_cpu) {
            /* Moved between the snapshot and the locks: retry from the
             * queue it is on now. */
            SWO_RQ_DISOWN(second);
            spin_unlock(SPINLOCK_AT(rq_lock, second));
            rq_unlock_masked(first);
            continue;
        }

        task_state_t st = __atomic_load_n(&task->state, __ATOMIC_ACQUIRE);
        if (st == TASK_READY) {
            /* Check the remove result (double-queue race, April 2026): a
             * READY task not on old_cpu's queue is in another mover's hands
             * and must not be linked into target_cpu's queue too. */
            if (remove_from_cpu_queue_locked(task, old_cpu)) {
                add_to_cpu_queue_locked(task, target_cpu);
                moved = true;
                rc = 0;
            } else {
                rc = 1;                 /* in transit: not moved (case 1) */
                /* Not in transit either (no steal from old_cpu can be
                 * between its two steps while this CPU holds old_cpu's
                 * lock; a wake sets in_transit before READY, and a landed
                 * enqueue clears it with release after writing
                 * assigned_cpu): on no queue, held by its owner. */
                if (unqueued != NULL &&
                    __atomic_load_n(&task->in_transit, __ATOMIC_ACQUIRE) == 0 &&
                    task->assigned_cpu == old_cpu) {
                    *unqueued = true;
                }
            }
        } else if (st == TASK_RUNNING) {
            rc = -1;                    /* switched in since the check above */
        } else {
            /* BLOCKED (its waker waits for wait_lock before queueing it) or
             * TERMINATED: on no queue, so assigned_cpu is only a placement
             * hint for its next wake. */
            RACE_INJECT_POINT(RI_S3_MIGRATE_HINT);
            task->assigned_cpu = target_cpu;
            rc = 0;
        }

        DEBUG_PRINT("Migrated task '%s' from CPU %u to CPU %u",
                    task->name, old_cpu, target_cpu);

        /* #195: migration trace event. Recorded inside the dual-locked
         * region to keep the event timestamp ordered with the state
         * change. No-op when tracing is disabled. */
        if (rc == 0) {
            sched_trace_record_migrate(task, old_cpu, target_cpu);
        }
        /* Under the locks, as in scheduler_add_task_to_cpu (#1396); only
         * for a task linked into target_cpu's queue, which is when the
         * notify below is sent. */
        if (moved) {
            SMP_WAKE_TRACE(target_cpu, task, SMP_WAKE_SITE_MIGRATE);
        }

        /* Unlock in reverse order */
        SWO_RQ_DISOWN(second);
        spin_unlock(SPINLOCK_AT(rq_lock, second));
        rq_unlock_masked(first);
        settled = true;
    }

    task_wait_unlock(task, flags);
    if (!settled) {
        WARN("sched_migrate_task: '%s' kept moving; retry budget exhausted",
             task->name);
    }

    /* Wake target CPU if it's parked (WFI or WFE; smp.h). spin_unlock's
     * SEV is a broadcast but gets consumed by one WFE cycle on each CPU
     * and never ends WFI; an explicit notify ensures target_cpu actually
     * re-checks its run queue after the migration is committed. Cheap
     * no-op when target_cpu == cpu_id(). Not needed when nothing was
     * queued there (a placement hint or a refusal). */
    if (moved) {
        smp_notify_cpu(target_cpu);
    }

    return rc;
}

int sched_migrate_task(struct task *task, uint32_t target_cpu)
{
    return migrate_task(task, target_cpu, NULL);
}

/*
 * task_kill's step for a READY or RUNNING task (#1147): terminate_on_rq_locked
 * without the owner case, so a READY task on no queue (in transit, or held by
 * its creator) is retried, not killed. Called with task->wait_lock held
 * through task_wait_lock_inspect().
 */
int scheduler_kill_task(struct task *task)
{
    return terminate_on_rq_locked(task, false) == 0 ? 0 : 1;
}

/*
 * Linked in this CPU's queue under its rq_lock, `task` runs none of its own
 * code and stays so: nobody can pick, steal or migrate it without that lock.
 * It can still be in schedule() on the CPU it leaves, on its own stack, with
 * on_cpu == 1 until its context is saved. A task
 * that is blocked or in transit is refused: its next enqueue can put it on
 * another CPU, under that CPU's lock only.
 */
bool sched_call_while_stopped(const struct task *task, void (*fn)(void *),
                              void *arg)
{
    irq_flags_t irq = irq_save();       /* pins this CPU */
    if (task == task_current()) {
        fn(arg);
        irq_restore(irq);
        return true;
    }
    const uint32_t cpu = cpu_id();
    irq_flags_t flags = rq_lock_irqsave(cpu);
    const struct task *t = cpu_rq(cpu)->head;
    while (t && t != task) {
        t = t->next;
    }
    if (t) {
        fn(arg);
    }
    rq_unlock_irqrestore(cpu, flags);
    irq_restore(irq);
    return t != NULL;
}

/* Built in every image: TEST_SOURCES (which call these) are linked into
 * production kernels too; only the suites' run is gated. */
/*
 * Test-only (#1241, #1147): the CPU whose run queue holds `task`, or -1.
 * Each queue is walked under its own rq_lock, so a task that moves between
 * queues during the scan can be missed; the reproductions call it only
 * while every mover is stopped.
 */
int sched_test_find_queued(const struct task *task)
{
    for (uint32_t cpu = 0; cpu < cpu_count; cpu++) {
        irq_flags_t flags = irq_save();
        if (!rq_lock_remote(cpu)) {
            irq_restore(flags);
            continue;
        }
        bool found = false;
        uint32_t steps = 0;
        for (struct task *t = cpu_rq(cpu)->head; t && steps < 2u * MAX_TASKS;
             t = t->next, steps++) {
            if (t == task) {
                found = true;
                break;
            }
        }
        rq_unlock_irqrestore(cpu, flags);
        if (found) {
            return (int)cpu;
        }
    }
    return -1;
}

/* Test-only: as sched_test_find_queued, and *assigned gets the task's
 * assigned_cpu read under the rq_lock of the queue that holds it, so the
 * pair is one consistent view even while steals move the task (a queued
 * task's assigned_cpu must name that queue). */
int sched_test_find_queued_assigned(const struct task *task, uint32_t *assigned)
{
    for (uint32_t cpu = 0; cpu < cpu_count; cpu++) {
        irq_flags_t flags = irq_save();
        if (!rq_lock_remote(cpu)) {
            irq_restore(flags);
            continue;
        }
        bool found = false;
        uint32_t steps = 0;
        for (struct task *t = cpu_rq(cpu)->head; t && steps < 2u * MAX_TASKS;
             t = t->next, steps++) {
            if (t == task) {
                found = true;
                *assigned = task->assigned_cpu;
                break;
            }
        }
        rq_unlock_irqrestore(cpu, flags);
        if (found) {
            return (int)cpu;
        }
    }
    return -1;
}

/* Test-only: unlink `task` from `cpu`'s run queue. True if it was there.
 * The task is then held by the caller (as after scheduler_remove_task). */
bool sched_test_dequeue(struct task *task, uint32_t cpu)
{
    if (cpu >= cpu_count) {
        return false;
    }
    irq_flags_t flags = irq_save();
    if (!rq_lock_remote(cpu)) {
        irq_restore(flags);
        return false;
    }
    int removed = remove_from_cpu_queue_locked(task, cpu);
    rq_unlock_irqrestore(cpu, flags);
    return removed != 0;
}

/* Test-only: unlink `task` from `cpu`'s run queue as sched_try_steal and
 * sched_rebalance_tick do (in_transit set under the lock): the task is in a
 * mover's hands until sched_test_enqueue. True if it was there. */
bool sched_test_dequeue_transit(struct task *task, uint32_t cpu)
{
    if (cpu >= cpu_count) {
        return false;
    }
    irq_flags_t flags = irq_save();
    if (!rq_lock_remote(cpu)) {
        irq_restore(flags);
        return false;
    }
    int removed = remove_from_cpu_queue_locked(task, cpu);
    if (removed) {
        task->in_transit = (uint8_t)(cpu_id() + 1u);
    }
    rq_unlock_irqrestore(cpu, flags);
    return removed != 0;
}

/* Test-only: link `task` into `cpu`'s run queue the way schedule() queues a
 * stolen task: under rq_lock[cpu], with no state check. */
void sched_test_enqueue(struct task *task, uint32_t cpu)
{
    if (cpu >= cpu_count) {
        return;
    }
    irq_flags_t flags = irq_save();
    if (!rq_lock_remote(cpu)) {
        irq_restore(flags);
        return;
    }
    add_to_cpu_queue_locked(task, cpu);
    rq_unlock_irqrestore(cpu, flags);
}

#if defined(ENABLE_BOOT_TESTS)
void sched_test_take_own_rq_lock(void)
{
    rq_lock_masked(cpu_id());
}

void sched_test_reopen_dead_cpu(uint32_t cpu)
{
    /* Its holder is gone, so there is nobody to unlock it. */
    spinlock_t *l = SPINLOCK_AT(rq_lock, cpu);
#if defined(CONFIG_LOCKDEP)
    l->ld_owner = 0;
#endif
    __atomic_store_n(&l->lock, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cpu_rq(cpu)->closed, 0u, __ATOMIC_RELEASE);
}
#endif

/*
 * Pick the next task to run on this CPU.
 */
static struct task *pick_next_task(uint32_t cpu)
{
    struct cpu_runqueue *rq = cpu_rq(cpu);

    if (rq->head) {
        /* The comment in `schedule()`'s zombie-cleanup block claimed
         * "the picker's TERMINATED/DESTROYED skip is the
         * authoritative guard against stale-queue races" — but the
         * old picker had no such skip. Add one now so a stale queue
         * head (e.g. a task whose `task_exit` raced its enqueue path)
         * panics here with a meaningful message instead of being
         * silently dispatched to a freed entry pointer. (#200/#606
         * investigation, 2026-05-02.) */
        if (rq->head->state == TASK_TERMINATED ||
            rq->head->state == TASK_DESTROYED) {
            panic("pick_next_task: stale TERMINATED/DESTROYED task at queue "
                  "head (CPU %u, task='%s', state=%d)",
                  cpu, rq->head->name, (int)rq->head->state);
        }
        sched_diag[cpu].picked++;
        return rq->head;
    }

    /* No ready tasks - run idle task. The idle struct's state is
     * never legitimately TERMINATED/DESTROYED (idle is perpetual);
     * if it is, the corruption happened upstream and the panic in
     * `schedule()` will surface it with a backtrace pointing to
     * the dispatch point rather than this picker. */
    return rq->idle_task;
}

#if defined(CONFIG_RACE_INJECT)
/* pd_race_points.h. Defined outside the CONFIG_WORK_STEALING block: the
 * forcing tests read it in every RACE_INJECT build (all zero without work
 * stealing), so a RACE_INJECT=ON WORK_STEALING=OFF kernel must link. */
volatile uint32_t pd_ri_steal_oncpu[MAX_CPUS];
#endif

#if CONFIG_WORK_STEALING
uint32_t sched_steal_trace_arm(void)
{
    /* Single caller (the bench, on CPU 0); the release orders the
     * caller's earlier stores before the new run number. Thieves only
     * compare the number against their own copy. */
    uint32_t run = steal_trace_run + 1;
    if (run == 0) {
        run = 1;
    }
    /* #1216 bin bounds in counter ticks, and the window-log origin. */
    static const uint32_t ph_us[STEAL_PH_BINS - 1] = {
        10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000 };
    static const uint32_t woff_us[STEAL_WOFF_BINS - 1] = {
        1, 2, 4, 8, 16, 32, 64 };
    uint64_t freq = timer_get_frequency();
    for (uint32_t i = 0; i < STEAL_PH_BINS - 1; i++) {
        steal_ph_bound[i] = (uint64_t)ph_us[i] * freq / 1000000ULL;
    }
    for (uint32_t i = 0; i < STEAL_WOFF_BINS - 1; i++) {
        steal_woff_bound[i] = (uint64_t)woff_us[i] * freq / 1000000ULL;
    }
    steal_trace_t0_cnt = timer_get_count();
    __atomic_store_n(&steal_trace_run, run, __ATOMIC_RELEASE);
    return run;
}

uint32_t sched_steal_trace_watch(void)
{
    return STEAL_TRACE_WATCH;
}

uint64_t sched_steal_trace_t0(void)
{
    return steal_trace_t0_cnt;
}

const struct steal_pdwin_cpu *sched_steal_pdwin(uint32_t cpu)
{
    return (cpu < MAX_CPUS) ? &steal_pdwin[cpu] : NULL;
}

static inline uint32_t steal_bin(const uint64_t *bound, uint32_t nbins,
                                 uint64_t d)
{
    uint32_t i = 0;
    while (i < nbins - 1 && d >= bound[i]) {
        i++;
    }
    return i;
}

/* Reset this CPU's per-run window fields at its first event of a new
 * run. The open window, its entry time and last_tick carry over. */
static inline void steal_pdwin_roll(struct steal_pdwin_cpu *w)
{
    uint32_t run = steal_trace_run;
    if (w->run == run) {
        return;
    }
    w->run = run;
    w->first_tick = 0;
    w->tick_n = 0;
    for (uint32_t r = 0; r < STEAL_WIN_NREASON; r++) {
        w->n[r] = 0;
        w->sum[r] = 0;
        w->max[r] = 0;
    }
    for (uint32_t b = 0; b < STEAL_PH_BINS; b++) {
        w->wph[b] = 0;
    }
    w->nlog = 0;
}

/* Called on `cpu` right after it set preempt_disabled[cpu]. A set
 * while a window is open (a nested set) is a no-op. */
void steal_pdwin_set(uint32_t cpu, uint32_t reason)
{
    if (cpu >= MAX_CPUS) {
        return;
    }
    struct steal_pdwin_cpu *w = &steal_pdwin[cpu];
    steal_pdwin_roll(w);
    if (w->win_open) {
        return;
    }
    uint64_t now = timer_get_count();
    w->cur_entry = now;
    w->cur_reason = reason;
    uint64_t lt = w->last_tick;
    if (lt != 0 && now >= lt) {
        w->wph[steal_bin(steal_ph_bound, STEAL_PH_BINS, now - lt)]++;
    }
    w->win_open = 1;
}

/* schedule()'s own set: 'P' if someone pushed onto this CPU's deque
 * since its last window closed, else 'O'. Inside a trampoline window
 * this is a nested set and keeps 'T'. */
void steal_pdwin_set_sched(uint32_t cpu)
{
    if (cpu >= MAX_CPUS) {
        return;
    }
    uint32_t pushed = steal_trace_dq[cpu].pushes !=
                      steal_pdwin[cpu].pushes_at_close;
    steal_pdwin_set(cpu, pushed ? STEAL_WIN_PUSH : STEAL_WIN_OTHER);
}

/* Called on `cpu` right after it cleared preempt_disabled[cpu]. */
void steal_pdwin_clear(uint32_t cpu)
{
    if (cpu >= MAX_CPUS) {
        return;
    }
    struct steal_pdwin_cpu *w = &steal_pdwin[cpu];
    steal_pdwin_roll(w);
    if (!w->win_open) {
        return;
    }
    uint64_t now = timer_get_count();
    uint64_t dur = now - w->cur_entry;
    uint32_t r = w->cur_reason;
    if (r < STEAL_WIN_NREASON) {
        w->n[r]++;
        w->sum[r] += dur;
        uint32_t d32 = dur > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)dur;
        if (d32 > w->max[r]) {
            w->max[r] = d32;
        }
    }
    uint32_t k = w->nlog;
    if (k < STEAL_WIN_LOG_LEN) {
        w->log_entry[k] = (int32_t)(int64_t)(w->cur_entry -
                                             steal_trace_t0_cnt);
        w->log_dur[k] = dur > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)dur;
        w->log_reason[k] = (uint8_t)r;
        w->nlog = k + 1;
    }
    w->pushes_at_close = steal_trace_dq[cpu].pushes;
    w->win_open = 0;
}

/* Hardware timer tick on `cpu`, from sched_note_hw_tick() in the timer
 * ISR (the coop path's synthetic ticks are not counted). */
void steal_pdwin_tick(uint32_t cpu)
{
    if (cpu >= MAX_CPUS) {
        return;
    }
    struct steal_pdwin_cpu *w = &steal_pdwin[cpu];
    steal_pdwin_roll(w);
    uint64_t now = timer_get_count();
    w->last_tick = now;
    if (w->first_tick == 0) {
        w->first_tick = now;
    }
    w->tick_n++;
}

void steal_pdwin_set_tick_asm(uint32_t cpu)
{
    steal_pdwin_set(cpu, STEAL_WIN_TICK);
}

void steal_pdwin_clear_asm(uint32_t cpu)
{
    steal_pdwin_clear(cpu);
}

const struct steal_trace_cpu *sched_steal_trace_cpu(uint32_t cpu)
{
    return (cpu < MAX_CPUS) ? &steal_trace[cpu] : NULL;
}

const struct steal_trace_dq *sched_steal_trace_dq(uint32_t cpu)
{
    return (cpu < MAX_CPUS) ? &steal_trace_dq[cpu] : NULL;
}

/* Record the outcome of one sched_try_steal() call on this CPU (#1203).
 * Plain stores to this CPU's own trace block only. */
static inline void steal_trace_note(struct steal_trace_cpu *tr,
                                    uint64_t now, uint8_t out)
{
    switch (out) {
    case STEAL_OUT_OK:    tr->ok++;      break;
    case STEAL_OUT_ISO:   tr->iso++;     break;
    case STEAL_OUT_STALE: tr->f_stale++; break;
    case STEAL_OUT_PD:    tr->f_pd++;    break;
    case STEAL_OUT_EMPTY: tr->f_empty++; break;
    default:              tr->f_other++; break;
    }
    if (out == STEAL_OUT_OK && tr->first_ok == 0) {
        tr->first_ok = now;
    }
    uint32_t n = tr->nlog;
    if (n < STEAL_TRACE_LOG_LEN) {
        tr->log_dt[n] = (uint32_t)(now - tr->first_att);
        tr->log_out[n] = out;
        tr->nlog = n + 1;
    }
}

/*
 * Attempt to steal one READY task from another CPU's run queue.
 *
 * Must be called with no rq_lock held (takes the victim's rq_lock
 * internally). Returns the stolen task on success — caller owns it and
 * must add it to their own run queue. Returns NULL if no task was
 * stolen after scanning all other CPUs.
 *
 * Stale pointers in the deque are discarded during validation; each
 * failed validation pops one stale entry so the deque does not
 * accumulate garbage indefinitely.
 *
 * #1203 instrumentation: every exit records an outcome in
 * steal_trace[this_cpu] (see steal_trace.h). It adds per-CPU counter
 * stores, one CNTPCT read per call, one plain load of the victim's
 * lock word before each spin_lock_irqsave, two loads of the deque
 * indices under the lock and, on a preempt_disabled skip, an unlocked
 * load of the victim deque's top and bottom. No locks, no atomics and
 * no prints; every branch the steal takes is unchanged.
 */
#if defined(CONFIG_RACE_INJECT)
/* S2 reproduction counters (steal_race.h); RACE_INJECT builds only. */
static volatile uint32_t s2_steal_on_cpu;
static volatile uint32_t s2_steal_current;

void steal_race_snapshot(struct steal_race_counts *out)
{
    out->steal_on_cpu = __atomic_load_n(&s2_steal_on_cpu, __ATOMIC_RELAXED);
    out->steal_current = __atomic_load_n(&s2_steal_current, __ATOMIC_RELAXED);
}
#endif

static struct task *sched_try_steal(uint32_t this_cpu)
{
    /* #105: per-CPU observability counters. `sched_diag[].steal_*` are
     * incremented on the THIEF's CPU (this_cpu) so a `cpu` shell
     * dump reports the per-core balance of attempts/hits/stale
     * discards/empty-victim scans. Count the isolated-CPU early-
     * out below as an attempt so the shell diag reads honestly —
     * an isolated CPU that entered sched_try_steal DID attempt,
     * we just choose not to probe victims. */
    sched_diag[this_cpu].steal_attempts++;

    struct steal_trace_cpu *tr = &steal_trace[this_cpu];
    uint64_t now = timer_get_count();
    uint32_t run = steal_trace_run;
    if (tr->run != run) {
        tr->run = run;
#if defined(SPINLOCK_SKIP_LOCKING)
        tr->lk_hw = 2;
#else
        tr->lk_hw = (uint32_t)spinlock_hw_enabled;
#endif
        tr->first_att = now;
        tr->first_ok = 0;
        tr->nlog = 0;
        for (uint32_t r = 0; r < STEAL_WIN_NREASON; r++) {
            tr->w_in[r] = 0;
        }
        tr->w_in_unk = 0;
        for (uint32_t b = 0; b < STEAL_WOFF_BINS; b++) {
            tr->w_off[b] = 0;
        }
        for (uint32_t b = 0; b < STEAL_PH_BINS; b++) {
            tr->ph_w[b] = 0;
            tr->ph_w_pd[b] = 0;
            tr->ph_own[b] = 0;
        }
    }
    tr->att++;
    tr->last_att = now;

    /* #1216: where this attempt falls against the watched CPU's tick
     * and preempt_disabled window, and against this CPU's own tick.
     * Plain loads of the watched CPU's flag and trace block; diagnostic
     * only, never acted on. */
    uint32_t ph_w_bin = STEAL_PH_BINS;   /* none: watched CPU not ticked */
    {
        uint32_t wc = STEAL_TRACE_WATCH;
        if (wc < cpu_count && wc != this_cpu) {
            const struct steal_pdwin_cpu *w = &steal_pdwin[wc];
            uint64_t wt = w->last_tick;
            if (wt != 0 && now >= wt) {
                ph_w_bin = steal_bin(steal_ph_bound, STEAL_PH_BINS, now - wt);
                tr->ph_w[ph_w_bin]++;
            }
            if (preempt_disabled[wc].v) {
                if (w->win_open) {
                    uint32_t r = w->cur_reason;
                    if (r < STEAL_WIN_NREASON) {
                        tr->w_in[r]++;
                    }
                    uint64_t e = w->cur_entry;
                    if (now >= e) {
                        tr->w_off[steal_bin(steal_woff_bound,
                                            STEAL_WOFF_BINS, now - e)]++;
                    }
                } else {
                    tr->w_in_unk++;
                }
            }
        }
        uint64_t ot = steal_pdwin[this_cpu].last_tick;
        if (ot != 0 && now >= ot) {
            tr->ph_own[steal_bin(steal_ph_bound, STEAL_PH_BINS, now - ot)]++;
        }
    }

    /* Isolated cores must never pull work from other CPUs — that's
     * the whole point of isolation. The S5 placement override
     * already refuses to *target* an isolated CPU; this closes the
     * symmetric hole where an isolated CPU would steal from a
     * non-isolated neighbour and then run its idle loop while
     * holding a general-purpose task that was explicitly routed
     * away from it (test_proactive_load_balance_respects_isolation
     * would otherwise flake when CPU 2 or 3 acted as a thief). */
    if (sched.isolated_cores & (1U << this_cpu)) {
        steal_trace_note(tr, now, STEAL_OUT_ISO);
        return NULL;
    }

    uint32_t probed = 0;      /* victims whose deque was locked and read */
    uint32_t n_empty = 0;     /* ... of which empty                      */
    uint32_t n_stale = 0;     /* entries popped and rejected             */
    uint32_t n_pd = 0;        /* victims skipped on preempt_disabled     */

    for (uint32_t i = 1; i < cpu_count; i++) {
        uint32_t victim = (this_cpu + i) % cpu_count;
        if (victim == this_cpu) {
            continue;
        }

        /* Cheap early-out: if the victim is currently inside its own
         * schedule() switch window (between rq_unlock_irqrestore and
         * switch_to), don't bother contending the lock it's almost
         * certainly about to take again.
         *
         * A hint only, read relaxed with no acquire (#1216). Nothing
         * below depends on it: a thief that read 0 just before the
         * victim set it can pop the victim's outgoing task (READY on
         * the victim's queue, context not yet saved) and does, in
         * test_steal_midswitch_outgoing_task. That steal is safe
         * because the task is taken off the victim's queue under
         * rq_lock[victim] (the victim set next->on_cpu = 1 when it
         * switched the task in, under the same lock, so the thief
         * reads it as 1 or a later 0) and the thief's schedule() never
         * switches in a task whose on_cpu it reads as 1
         * (pick_ready_locked, load-acquire paired with the
         * store-release in sched_finish_switch after switch_to has
         * saved the context; ADR 0008). With that check removed the
         * same test switches the task in from its stale context
         * (S2 mutation evidence). An acquire here would order nothing
         * useful: the flag is cleared before the victim's next
         * schedule() and does not cover the save. */
        if (__atomic_load_n(&preempt_disabled[victim].v, __ATOMIC_RELAXED)) {
            SLOT_TRACE(ST_STEAL_PD, NULL, victim, 1, 0);
            n_pd++;
            tr->v_pd++;
            /* Unlocked snapshot: did the skipped victim look like it
             * had work? Diagnostic only, never acted on. */
            if (!steal_deque_is_empty(&cpu_steal_deques[victim])) {
                tr->v_pd_work++;
            }
            continue;
        }
        /* #1284 forcing: the victim may enter its switch window after the
         * early-out above read 0; empty unless RACE_INJECT. */
        RACE_INJECT_POINT(RI_S1_STEAL_AFTER_PD);

        /* S2 reproduction: hold the thief here so the victim can enter
         * its switch window after the read above (empty unless
         * RACE_INJECT=ON). */
        RACE_INJECT_POINT(RI_S2_STEAL_AFTER_PD);

        /* Drain any stale pointers along with finding a live one. Bounded
         * by deque capacity so this loop cannot spin forever. */
        int victim_had_entry = 0;
        probed++;
        for (uint32_t probe = 0; probe < STEAL_DEQUE_CAPACITY; probe++) {
            uint32_t captured_gen = 0;
#if defined(CONFIG_SWO_DIAG)
            swo_pc[this_cpu].steal_probes++;
#endif
            /* #1203: was the lock held when this thief arrived? Plain
             * load; the acquisition below is unchanged. */
            if (SPINLOCK_AT(steal_deque_lock, victim)->lock != 0) {
                tr->v_busy++;
            }
            /* Serialize this steal against owner's pushes / other
             * thieves' steals on the same victim's deque. Held
             * briefly (for the pop) and released before we take
             * rq_lock[victim] — the two locks are never held
             * together so no ordering constraint exists between
             * them. */
            irq_flags_t sd_flags = irq_save();
            if (!remote_lock(SPINLOCK_AT(steal_deque_lock, victim), victim)) {
                irq_restore(sd_flags);
                break;  /* it died with the lock: try next victim */
            }
            int was_nonempty =
                !steal_deque_is_empty(&cpu_steal_deques[victim]);
            struct task *candidate =
                steal_deque_steal(&cpu_steal_deques[victim], &captured_gen);
            if (was_nonempty &&
                steal_deque_is_empty(&cpu_steal_deques[victim])) {
                /* #1203: this steal took the last entry (or skipped the
                 * last NULL slots): the deque was last non-empty now. */
                steal_trace_dq[victim].drains++;
                steal_trace_dq[victim].drain_ts = now;
                steal_trace_dq[victim].drain_run = run;
            }
            spin_unlock_irqrestore(SPINLOCK_AT(steal_deque_lock, victim), sd_flags);
            if (!candidate) {
                break;  /* Empty — try next victim */
            }
            victim_had_entry = 1;

            irq_flags_t flags = irq_save();
            if (!rq_lock_remote(victim)) {
                irq_restore(flags);
                break;
            }

            /* Generation check (#139) closes the ABA window: if this
             * deque slot captured a previous life of the task_table
             * slot (same pointer, new logical task), the live
             * task->generation differs and we must discard even
             * though state/affinity/assigned_cpu may all read as
             * valid for the current resident. Checked first so we
             * don't bother with the full structural validation for
             * an entry we already know is stale.
             *
             * #1203: the conjunction is unrolled so the trace can name
             * the first clause that failed. Evaluation order and the
             * short-circuit (remove only when every check before it
             * held) match the original single && expression. */
            int stealable = 0;
            if (candidate->generation != captured_gen) {
                tr->v_gen++;
            } else if (candidate->state != TASK_READY) {
                tr->v_state++;
            } else if (candidate->assigned_cpu != victim) {
                tr->v_cpu++;
            } else if (candidate->cpu_affinity != CPU_AFFINITY_ANY) {
                tr->v_aff++;
            } else if (!remove_from_cpu_queue_locked(candidate, victim)) {
                tr->v_rm++;
            } else {
                stealable = 1;
                /* In this thief's hands until schedule() queues it on
                 * this_cpu (add_to_cpu_queue_locked clears it), under
                 * rq_lock[victim] as it leaves the queue: nothing marks it
                 * TERMINATED meanwhile (scheduler_terminate_task). */
                candidate->in_transit = (uint8_t)(this_cpu + 1u);
            }

#if defined(CONFIG_RACE_INJECT)
            /* S2: a steal of a task that is still on a CPU (on_cpu 1):
             * the victim's outgoing task mid-switch (#1216) or a waiter
             * made READY before it switched away (#1122). Safe because
             * of the switch-in check in pick_ready_locked; counted so
             * the reproductions can show they reached the window. */
            if (stealable && __atomic_load_n(&candidate->on_cpu, __ATOMIC_RELAXED)) {
                __atomic_fetch_add(&s2_steal_on_cpu, 1, __ATOMIC_RELAXED);
                if (task_current_on_cpu(victim) == candidate) {
                    __atomic_fetch_add(&s2_steal_current, 1, __ATOMIC_RELAXED);
                }
            }
#endif
            SLOT_TRACE(ST_STEAL_TRY, candidate, victim, preempt_disabled[victim].v,
                       (stealable ? 1 :
                        candidate->generation != captured_gen ? 2 :
                        candidate->state != TASK_READY ? 3 :
                        candidate->assigned_cpu != victim ? 4 :
                        candidate->cpu_affinity != CPU_AFFINITY_ANY ? 5 : 6) |
                       ((uint64_t)(task_current_on_cpu(victim) == candidate) << 8));
            rq_unlock_irqrestore(victim, flags);

            if (stealable) {
#if defined(CONFIG_RACE_INJECT)
                /* #1284 forcing evidence (pd_race_points.h): taken while
                 * its previous CPU was still switching it out. Read after
                 * the victim's rq_lock was dropped, so a 1 here is a 1
                 * the candidate still had after the removal. */
                if (__atomic_load_n(&candidate->on_cpu, __ATOMIC_ACQUIRE)) {
                    pd_ri_steal_oncpu[this_cpu]++;
                }
#endif
                sched_diag[this_cpu].steal_successes++;
                steal_trace_note(tr, now, STEAL_OUT_OK);
                return candidate;
            }
            /* Otherwise: stale pointer (structural mismatch or
             * generation mismatch), already popped from deque. Loop
             * again to drain another entry on the same victim. */
            sched_diag[this_cpu].steal_stale++;
            n_stale++;
        }
        if (!victim_had_entry) {
            sched_diag[this_cpu].steal_empty_victim++;
            tr->v_empty++;
            n_empty++;
        }
    }

    uint8_t out;
    if (n_stale > 0) {
        out = STEAL_OUT_STALE;
    } else if (n_pd > 0) {
        out = STEAL_OUT_PD;
        if (ph_w_bin < STEAL_PH_BINS) {
            tr->ph_w_pd[ph_w_bin]++;
        }
    } else if (probed > 0 && n_empty == probed) {
        out = STEAL_OUT_EMPTY;
    } else {
        out = STEAL_OUT_OTHER;
    }
    steal_trace_note(tr, now, out);
    return NULL;
}
#else
/* #1216 window hooks: no trace without work stealing. */
void steal_pdwin_set(uint32_t cpu, uint32_t reason) { (void)cpu; (void)reason; }
void steal_pdwin_set_sched(uint32_t cpu) { (void)cpu; }
void steal_pdwin_clear(uint32_t cpu) { (void)cpu; }
void steal_pdwin_tick(uint32_t cpu) { (void)cpu; }
void steal_pdwin_set_tick_asm(uint32_t cpu) { (void)cpu; }
void steal_pdwin_clear_asm(uint32_t cpu) { (void)cpu; }
#endif /* CONFIG_WORK_STEALING */

/*
 * Per-CPU CNTPCT value of the most recent scheduler tick, from either
 * source: the hardware timer ISR (sched_note_hw_tick) or the
 * cooperative tick synthesized in schedule() (coop_preempt_maybe_tick).
 *
 * One cache line per CPU (cacheline.h, #1263): each CPU stores its own
 * element on every tick. volatile prevents the compiler from holding
 * stale values across the coop_preempt tick computation.
 *
 * Compiled on every platform so the hardware-tick bookkeeping can be
 * tested on QEMU, where COOP_PREEMPT is never built.
 */
static percpu_u64_t coop_last_tick_cntpct[MAX_CPUS];

/*
 * Record that the hardware timer just ticked on `cpu` (#1047).
 *
 * Builds with both a hardware tick and COOP_PREEMPT (Jetson with
 * JETSON_HW_TICK=ON SECONDARY_PREEMPT=OFF, the default until #1050) would
 * otherwise count each 10 ms period twice: once in the timer ISR and
 * again when schedule() finds the cooperative deadline expired. Once
 * #1047 unmasked IRQs at task entry, Jetson CPU 0 on that build showed
 * exactly twice the ticks of CPUs 1-5. Resetting the cooperative deadline
 * here means the synthetic tick only fires when the hardware tick
 * has been missing for a full period.
 */
void sched_note_hw_tick(uint32_t cpu)
{
    if (cpu < MAX_CPUS) {
        coop_last_tick_cntpct[cpu].v = timer_get_count();
    }
    steal_pdwin_tick(cpu);   /* #1216 trace: no-op without work stealing */
}

uint64_t sched_last_tick_cntpct(uint32_t cpu)
{
    return (cpu < MAX_CPUS) ? coop_last_tick_cntpct[cpu].v : 0;
}

#if defined(COOP_PREEMPT)
/*
 * Cooperative-preemption tick driver.
 *
 * Pi 5's GICv2 + TF-A configuration does not deliver timer IRQs to EL1
 * (confirmed by Phase 1 diagnostics: HPPIR shows IRQ 30 pending, but
 * no exception vector ever fires). Rather than block preemption
 * entirely, drive scheduler_tick() from schedule() whenever CNTPCT_EL0
 * has advanced by >= one tick period (10 ms at 100 Hz) on this CPU
 * since the last synthetic tick. This gives "cooperative preemption":
 * scheduling decisions — AI policy, deadline boosts, migration —
 * become observable at the next yield or schedule() call, which covers
 * any workload that polls UART / message queues / locks.
 *
 * Tasks that busy-wait without yielding won't preempt mid-execution;
 * that's a known limitation documented in the coop-preempt rationale.
 */
/* timer_handler_count and pit_ticks are declared in timer.h. */

void scheduler_tick(void);

static inline void coop_preempt_maybe_tick(uint32_t cpu)
{
    uint64_t freq = timer_get_frequency();
    if (freq == 0) {
        return;
    }
    uint64_t period = freq / TIMER_HZ;       /* cycles per tick */
    uint64_t now = timer_get_count();
    uint64_t last = coop_last_tick_cntpct[cpu].v;
    if (last == 0) {
        coop_last_tick_cntpct[cpu].v = now;
        /* Publish the initial timestamp so subsequent reads on this
         * CPU — and any observer — see the non-zero marker. */
        __asm__ volatile("dmb ish" ::: "memory");
        return;
    }
    if (now - last < period) {
        return;
    }

    /* Catch up — if we haven't scheduled in a long time (idle wfi or
     * long busy-wait), replay one tick and advance our marker by one
     * period. We only do one call per schedule entry to keep this path
     * bounded; the next schedule() call will catch up further. */
    coop_last_tick_cntpct[cpu].v = last + period;

    /* dmb before bumping the global counters so any observer reading
     * timer_handler_count / pit_ticks sees our timestamp update as
     * already committed. The coop_last_tick_cntpct slot itself is
     * per-CPU, but the globals below are observed across CPUs. */
    __asm__ volatile("dmb ish" ::: "memory");

    /* Mirror what the real timer ISR does so downstream counters and
     * sleeper wakeups work: bump the global tick counters, then call
     * scheduler_tick to drive the policy. timer_handler_count doubles
     * as "cooperative preemption is live" in the `cpu` diag output. */
    timer_handler_count++;
    pit_ticks++;

    /* scheduler_tick would recursively call schedule() on the non-
     * SECONDARY_PREEMPT path; suppress that recursion by holding
     * preempt_disabled across the call. We're already inside schedule()
     * and about to pick next — the tick's policy work should run but
     * its "schedule now" side effect is redundant.
     *
     * Save-and-restore preempt_disabled so we don't clobber state the
     * outer schedule() may have set earlier (at boot, scheduler_start
     * pre-sets preempt_disabled=1 before first switch_to). */
    int prev_preempt_disabled = preempt_disabled[cpu].v;
    PD_STORE(cpu, 1, PDW_SITE_COOP_SET);            /* #1287 W3 */
    steal_pdwin_set(cpu, STEAL_WIN_COOP);           /* #1216 trace */
    scheduler_tick();
    PD_STORE(cpu, prev_preempt_disabled, PDW_SITE_COOP_RESTORE);
    if (!prev_preempt_disabled) {
        steal_pdwin_clear(cpu);                     /* #1216 trace */
    }
}

/*
 * Voluntary preemption point — Track A of the Pi 5 preemption plan.
 *
 * Called from in-tree CPU-bound loops via the slm_preempt_point()
 * macro in <preempt_point.h>. Cheap when the quantum hasn't expired
 * (CNTPCT load, sub, compare, not-taken branch). Falls through to
 * schedule() when ≥10 ms has elapsed on this CPU since the last
 * coop tick — schedule() then runs coop_preempt_maybe_tick() and
 * may switch_to() a different runnable task.
 *
 * IMPORTANT — caller invariant: must NOT be invoked from inside a
 * spinlock-held region. SLM-OS's `spin_lock` / `spin_lock_irqsave`
 * (kernel/include/spinlock.h) do NOT bump `preempt_disabled[]`, so
 * the early-out below does not protect such callers — schedule()
 * would run with the lock still held, and another task contending
 * the same lock on this CPU would spin forever (spin loops do not
 * call slm_preempt_point()). The `preempt_disabled[cpu]` check
 * exists to skip recursion when the scheduler itself is in the
 * middle of a context switch, not to legitimize lock-held callers.
 */
volatile uint64_t slm_preempt_point_calls;
volatile uint64_t slm_preempt_point_schedule_calls;

void slm_preempt_check_and_yield(void)
{
    uint32_t cpu = cpu_id();
    if (cpu >= MAX_CPUS) {
        return;
    }

    slm_preempt_point_calls++;

    /* Skip when the scheduler is already mid-context-switch on this
     * CPU — recursing into schedule() through the preempt-point would
     * just re-enter the same code path. NOTE: this does NOT cover
     * spinlock-held callers; see the function header comment. */
    if (preempt_disabled[cpu].v) {
        return;
    }

    uint64_t freq = timer_get_frequency();
    if (freq == 0) {
        return;
    }
    uint64_t period = freq / TIMER_HZ;
    uint64_t now = timer_get_count();
    uint64_t last = coop_last_tick_cntpct[cpu].v;

    /* Fast path: quantum hasn't elapsed. The `last == 0` arm covers
     * the bootstrap case before the first real tick — we want to
     * fall through into schedule() once on first call so the
     * deadline gets seeded by coop_preempt_maybe_tick. */
    if (last != 0 && (now - last) < period) {
        return;
    }

    slm_preempt_point_schedule_calls++;
    LOCKDEP_MIGHT_SLEEP("slm_preempt_check_and_yield");
    schedule();
}
#endif /* COOP_PREEMPT */

/* ---- Periodic load rebalance (D1 / P2-4) ----
 *
 * Every REBALANCE_INTERVAL_TICKS timer ticks on BSP, migrate one
 * task from the busiest run queue to the idlest if the imbalance
 * exceeds REBALANCE_IMBALANCE_MIN. Respects cpu_affinity, never
 * touches the idle task, single-threaded (BSP-only) to keep the
 * decision racing-free. Called from the active policy's tick().
 */
#define REBALANCE_INTERVAL_TICKS   100
#define REBALANCE_IMBALANCE_MIN    2

#define SCHED_REBALANCE_DEFAULT_ENABLED       1u
#define SCHED_REBALANCE_DEFAULT_INTERVAL_TICKS REBALANCE_INTERVAL_TICKS
#define SCHED_REBALANCE_DEFAULT_IMBALANCE_MIN REBALANCE_IMBALANCE_MIN

static uint64_t rebalance_tick_counter;
static uint64_t rebalance_migrations;

static void sched_rebalance_config_defaults(
    struct sched_runtime_rebalance_config *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->feature_version = SCHED_MODEL_FEATURE_VERSION_V1;
    cfg->action_version = SCHED_MODEL_ACTION_VERSION_V1;
    cfg->enabled = SCHED_REBALANCE_DEFAULT_ENABLED;
    cfg->interval_ticks = SCHED_REBALANCE_DEFAULT_INTERVAL_TICKS;
    cfg->imbalance_min = SCHED_REBALANCE_DEFAULT_IMBALANCE_MIN;
}

void sched_rebalance_tick(uint32_t cpu)
{
    struct sched_runtime_rebalance_config runtime_cfg;

    /* Single-threaded: only BSP drives the rebalance decision. */
    if (cpu != 0) {
        return;
    }

    sched_rebalance_config_defaults(&runtime_cfg);
#ifdef CONFIG_AI_SCHEDULER
    (void)sched_runtime_rebalance_config_snapshot(&runtime_cfg);
#endif
    if (runtime_cfg.enabled == 0u) {
        return;
    }

    rebalance_tick_counter++;
    if ((rebalance_tick_counter % runtime_cfg.interval_ticks) != 0) {
        return;
    }

    if (cpu_count < 2) {
        return;
    }

    /* Snapshot-then-decide. Reading ready_count without a lock is
     * racy, but the final migration locks, so a stale snapshot only
     * means we rebalance "close to optimal". */
    uint32_t busy_cpu = 0;
    uint32_t idle_cpu = 0;
    uint32_t max_ready = 0;
    uint32_t min_ready = UINT32_MAX;
    for (uint32_t i = 0; i < cpu_count; i++) {
        uint32_t ready = cpu_rq(i)->ready_count;
        if (ready > max_ready && !cpu_rq(i)->closed) {
            max_ready = ready;
            busy_cpu = i;
        }
        /* Only a running CPU receives. One that stopped may still give: what
         * waits on its queue is taken off it, as a thief would. */
        if (ready < min_ready && cpu_is_online(i)) {
            min_ready = ready;
            idle_cpu = i;
        }
    }
    if (busy_cpu == idle_cpu) {
        return;
    }
    if (max_ready < (uint32_t)(min_ready + runtime_cfg.imbalance_min)) {
        return;
    }

    /* Walk busy CPU's queue under its rq_lock, pick first migratable
     * task (CPU_AFFINITY_ANY, not idle, state READY), dequeue. */
    struct cpu_runqueue *busy_rq = cpu_rq(busy_cpu);
    irq_flags_t flags = irq_save();
    if (!rq_lock_remote(busy_cpu)) {
        irq_restore(flags);
        return;
    }

    struct task *candidate = NULL;
    for (struct task *t = busy_rq->head; t != NULL; t = t->next) {
        if (t == busy_rq->idle_task) {
            continue;
        }
        if (t->cpu_affinity != CPU_AFFINITY_ANY) {
            continue;
        }
        if (t->state != TASK_READY) {
            continue;
        }
        candidate = t;
        break;
    }

    if (candidate) {
        remove_from_cpu_queue_locked(candidate, busy_cpu);
        /* In this function's hands until the enqueue below: a terminate
         * must not mark it TERMINATED meanwhile (the enqueue would link a
         * TERMINATED task; scheduler_terminate_task retries instead). */
        candidate->in_transit = 1;      /* this is CPU 0 */
    }

    rq_unlock_irqrestore(busy_cpu, flags);

    if (!candidate) {
        return;
    }

    /* The candidate is in hand and must land somewhere, even if idle_cpu
     * stops now, so it is queued as a wake-up is, which nothing refuses.
     * scheduler_wake_task_on handles rq_lock + smp_notify_cpu on
     * the destination CPU, and add_to_cpu_queue_locked writes
     * assigned_cpu = idle_cpu under rq_lock[idle_cpu] (the only place a
     * READY task's assigned_cpu is written, kernel/CLAUDE.md, #1241).
     * Until then assigned_cpu still names busy_cpu, whose queue no longer
     * holds the candidate: a remover or sched_migrate_task that locks
     * busy_cpu finds it absent (remove result 0) and leaves it to this
     * enqueue. The candidate's state is not rewritten here: it was READY
     * under the lock, and stays READY until this enqueue, because nothing
     * marks a READY task TERMINATED while in_transit is set (task_kill and
     * scheduler_terminate_task retry until it is queued).
     *
     * Between the unlock above and the enqueue a thief on a third CPU
     * could pop the candidate's stale deque entry on busy_cpu's deque. It
     * then acquires rq_lock[busy_cpu], runs the validation in
     * `sched_try_steal`, and reaches
     * `remove_from_cpu_queue_locked(candidate, busy_cpu)`, which returns 0
     * because the candidate was already removed under the lock, so the
     * thief discards the entry as stale. */
    /* Test hook: a terminate racing the rebalance (in_transit). */
    RACE_INJECT_POINT(RI_S3_REBALANCE_IN_HAND);
    scheduler_wake_task_on(candidate, idle_cpu);

    rebalance_migrations++;
}

uint64_t sched_rebalance_get_migrations(void)
{
    return rebalance_migrations;
}

/* ---- A CPU that died (#1733; sched.h) ----
 *
 * The dead CPU executes nothing any more, so what it owned stands still. What
 * it shared does not: another CPU may wake, kill, steal or destroy its tasks
 * meanwhile, so they are changed under the same locks as ever.
 */

/* A lock the dead CPU may have taken with it. The CPU takes no lock any more,
 * so one that is seen free can be waited for without a bound from then on. */
static bool lock_survived(spinlock_t *l)
{
    const uint64_t t0 = timer_get_count();
    do {
        if (spin_trylock(l)) {
            spin_unlock(l);
            return true;
        }
        lock_wait_relax();
    } while (timer_get_count() - t0 < timer_get_frequency() / 1000u * RQ_DEAD_LOCK_MS);
    return false;
}

/* The CPU ran the task, or was switching out of it or into it. Exact, and it
 * stands still until end_dead_task() clears it. */
static bool died_in(const struct task *t, uint32_t cpu)
{
    return __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == cpu + 1u &&
           t->id != 0 && !is_idle_task(t);
}

/* Whether the CPU took its rq_lock with it. Written by sched_dead_cpu_ok() for
 * the sched_settle_dead_cpu() that follows. Not the same as rq->closed: the
 * queue is also closed if only the deque's lock is lost, and then a live CPU
 * may be holding the rq_lock. */
static bool rq_lock_lost[MAX_CPUS];

bool sched_dead_cpu_ok(uint32_t cpu)
{
    rq_lock_lost[cpu] = !lock_survived(SPINLOCK_AT(rq_lock, cpu));
    bool ok = !rq_lock_lost[cpu];
#if CONFIG_WORK_STEALING
    ok = lock_survived(SPINLOCK_AT(steal_deque_lock, cpu)) && ok;
#endif
    /* Also undoes the verdict of a waiter that was wrong. */
    __atomic_store_n(&cpu_rq(cpu)->closed, ok ? RQ_OPEN : RQ_ABANDONED,
                     __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *t = task_slot(i);
        if (died_in(t, cpu)) {
            ok = lock_survived(&t->wait_lock.lock) && ok;
        }
    }
    return ok;
}

void sched_cpu_not_dead(uint32_t cpu)
{
    __atomic_store_n(&cpu_rq(cpu)->closed, RQ_OPEN, __ATOMIC_RELAXED);
}

static void dead_list_add(struct sched_dead_list *out, struct task *t,
                          enum sched_dead_fate fate)
{
    if (out->count < MAX_TASKS) {
        out->task[out->count].id = t->id;
        out->task[out->count].fate = fate;
        memcpy(out->task[out->count].name, t->name, TASK_NAME_LEN);
        /* Only a task that ends takes its mutexes with it. */
        out->task[out->count].mutexes =
            fate == SCHED_DEAD_MOVED || fate == SCHED_DEAD_KEPT
                ? 0 : __atomic_load_n(&t->pi_mutexes_held, __ATOMIC_RELAXED);
        out->count++;
    }
}

/* End a task that was on the dead CPU. Its slot stays its own until on_cpu is
 * cleared. */
static void end_dead_task(struct task *t, struct sched_dead_list *out)
{
    const bool lost = !lock_survived(&t->wait_lock.lock);
    if (lost) {
        /* The CPU was inspecting the task itself, so nobody else gets to it,
         * and it is on no queue (the CPU is being retired) and in no wait. */
        for (task_state_t st = TASK_RUNNING; st == TASK_RUNNING || st == TASK_READY;) {
            if (__atomic_compare_exchange_n(&t->state, &st, TASK_TERMINATED, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                break;
            }
        }
    } else {
        scheduler_terminate_task(t);
    }
    if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED) {
        dead_list_add(out, t, SCHED_DEAD_STUCK);
        return;
    }
    /* Not before it has ended: until then an unlock on another CPU can hand a
     * mutex to a task that died while it was blocking on it. on_cpu keeps the
     * slot meanwhile. */
    t->slot_fate = lost || __atomic_load_n(&t->pi_mutexes_held, __ATOMIC_RELAXED) != 0
                       ? TASK_SLOT_LOST : TASK_SLOT_ORPHAN;
    dead_list_add(out, t, SCHED_DEAD_RUNNING);
    __atomic_store_n(&t->on_cpu, 0, __ATOMIC_RELEASE);
}

/*
 * Take the tasks off the dead CPU's queue into held[], in_transit as a steal
 * does, but for those that stay: pinned ones if `restart`. One the CPU died in
 * (it had just queued it again) is left to end_dead_task().
 *
 * With the rq_lock lost the CPU stopped inside a change of the list. The order
 * of the stores (RQ_LINK_ORDER) keeps what is linked walkable at every point,
 * unless the fault was a damaged link: the walk ends at a pointer that is no
 * task. No entry is a reused slot,
 * because nobody ends a task on an abandoned queue (terminate_on_closed_rq).
 */
static uint32_t empty_dead_queue(uint32_t cpu, bool restart, struct task **held,
                                 struct sched_dead_list *out)
{
    struct cpu_runqueue *rq = cpu_rq(cpu);
    uint32_t n = 0, steps = 0;
    for (struct task *t = rq->head, *next; t != NULL && task_is_slot(t) &&
                                           steps < MAX_TASKS; t = next, steps++) {
        next = t->next;
        const bool on_dead = died_in(t, cpu);
        if (restart && (on_dead || t->cpu_affinity == cpu)) {
            t->in_transit = 0;          /* it is queued, whatever it says */
            if (!on_dead) {
                dead_list_add(out, t, SCHED_DEAD_KEPT);
            }
            continue;
        }
        if (restart) {
            (void)remove_from_cpu_queue_locked(t, cpu);
        } else {
            t->next = NULL;
        }
        if (!on_dead && t->state == TASK_READY) {
            t->in_transit = 1;
            held[n++] = t;
        }
    }
    if (!restart) {
        rq->head = NULL;
        rq->tail = NULL;
        rq->ready_count = 0;
        /* Release: who sees it also sees in_transit above. */
        __atomic_store_n(&rq->closed, RQ_SETTLED, __ATOMIC_RELEASE);
    }
    return n;
}

void sched_settle_dead_cpu(uint32_t cpu, bool restart, struct sched_dead_list *out)
{
    struct cpu_runqueue *rq = cpu_rq(cpu);
    struct task *held[MAX_TASKS];
    out->count = 0;

    /* Plainly, not through rq_lock_remote(): the queue may be closed, and a
     * live CPU that still holds the lock gives it back. */
    const bool locked = !rq_lock_lost[cpu];
    if (locked) {
        rq_lock_masked(cpu);
    }
    uint32_t n = empty_dead_queue(cpu, restart, held, out);
    out->exited = rq->zombie;
    out->exited_gen = rq->zombie_gen;
    rq->zombie = NULL;
    if (locked) {
        rq_unlock_masked(cpu);
    }

    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *t = task_slot(i);
        if (died_in(t, cpu)) {
            end_dead_task(t, out);
        } else if (t->id != 0 && t->state == TASK_READY &&
                   __atomic_load_n(&t->in_transit, __ATOMIC_ACQUIRE) == cpu + 1u) {
            /* Stolen by the CPU, which stopped before it queued it. Those from
             * the CPU's own queue have 1 there by now. */
            t->in_transit = 1;
            held[n++] = t;
        }
    }
    task_clear_current_on(cpu);
    switch_in_waiting[cpu].v = NULL;

    for (uint32_t i = 0; i < n; i++) {
        struct task *t = held[i];
        if (t->cpu_affinity == cpu) {
            dead_list_add(out, t, SCHED_DEAD_ENDED);
            end_unqueueable(t);
        } else {
            dead_list_add(out, t, SCHED_DEAD_MOVED);
            scheduler_wake_task(t);
        }
    }
}

void sched_reap_exited(const struct sched_dead_list *dead)
{
    if (dead->exited != NULL) {
        (void)task_destroy_gen(dead->exited, dead->exited_gen);
    }
}

/*
 * Schedule - select next task and switch to it (per-CPU).
 */
void schedule(void)
{
    /*
     * Pin the CPU id (#1242, ADR 0008 part 1). Mask the tick's interrupt
     * class before reading cpu_id() and keep it masked through the
     * cooperative tick, the steal prelude and the locked section, up to the
     * unlock that opens the switch window. current leaves this CPU only by
     * switching out, which needs a schedule(); with the tick masked no
     * nested schedule() can run here (tick ISR, trampoline arming and the
     * x86 resched IPI are interrupt paths, and nothing below calls
     * schedule()), so from the read to the unlock this CPU is this_cpu and
     * every per-CPU field below is this CPU's. Before this, a tick between
     * an unmasked read and the lock let the task be preempted, moved and
     * resumed elsewhere with the old id: it then worked on another CPU's
     * run queue, idle task and preempt flag.
     */
    irq_flags_t flags = sched_irq_save();
    uint32_t this_cpu = cpu_id();
    struct cpu_runqueue *rq = cpu_rq(this_cpu);
    uint32_t lock_site = 1;            /* SWITCH_CHECK probe site */
    sched_diag[this_cpu].schedule++;
    SWO_PHASE(this_cpu, SWO_PH_ENTER, 0);
#if defined(CONFIG_SWO_DIAG)
    uint64_t swo_t0 = timer_get_count();
#endif

#if defined(COOP_PREEMPT)
    /* Cooperative preemption: drive scheduler_tick off CNTPCT when the
     * hardware timer IRQ path isn't delivering (see issue #99). */
    coop_preempt_maybe_tick(this_cpu);
#endif

#if CONFIG_WORK_STEALING
    /*
     * Work-stealing: if the local queue is empty, try to pull a task
     * from another CPU before falling through to idle. Done outside the
     * local rq_lock to avoid nesting with the victim's rq_lock. The
     * read of rq->head is racy (another CPU may add work just after we
     * check), but missing a task is benign — we just go idle and the
     * next schedule() call picks it up.
     */
    if (!rq->head) {
#if defined(CONFIG_SWO_DIAG)
        uint64_t swo_s0 = timer_get_count();
        uint32_t swo_p0 = swo_pc[this_cpu].steal_probes;
#endif
        struct task *stolen = sched_try_steal(this_cpu);
#if defined(CONFIG_SWO_DIAG)
        {
            uint32_t us = swo_diag_us(swo_s0);
            if (us > swo_pc[this_cpu].steal_max_us) {
                swo_pc[this_cpu].steal_max_us = us;
                swo_pc[this_cpu].steal_max_probes =
                    swo_pc[this_cpu].steal_probes - swo_p0;
            }
        }
#endif
        if (stolen) {
            /* Test hook: a terminate racing the steal (in_transit). */
            RACE_INJECT_POINT(RI_S3_STEAL_IN_HAND);
            rq_lock_masked(this_cpu);
            add_to_cpu_queue_locked(stolen, this_cpu);
            rq_unlock_masked(this_cpu);
        }
    }
#endif

relock:
#if defined(CONFIG_SWO_DIAG)
    {
        uint64_t swo_l0 = timer_get_count();
        uint32_t spins = 0;
        uint32_t word0 = SPINLOCK_AT(rq_lock, this_cpu)->lock;
        uint32_t own0 = swo_rq_owner[this_cpu].v;
        uint32_t own1 = 0;
        bool sampled = false;
        lockdep_spin_wait(SPINLOCK_AT(rq_lock, this_cpu));  /* blocking acquire */
        while (!spin_trylock(SPINLOCK_AT(rq_lock, this_cpu))) {
            spins++;
            if (!sampled && swo_diag_us(swo_l0) > 1000) {
                own1 = swo_rq_owner[this_cpu].v;
                sampled = true;
            }
#if defined(PLATFORM_X86_64)
            __asm__ volatile("pause" ::: "memory");
#else
            __asm__ volatile("yield" ::: "memory");
#endif
        }
        SWO_RQ_OWN(this_cpu, __LINE__);
        SLOT_TRACE_RQ_LOCKED(this_cpu);
        uint32_t lw = swo_diag_us(swo_l0);
        if (lw > swo_pc[this_cpu].lockw_max_us) {
            swo_pc[this_cpu].lockw_max_us = lw;
            swo_pc[this_cpu].lockw_spins = spins;
            swo_pc[this_cpu].lockw_word0 = word0;
            swo_pc[this_cpu].lockw_own0 = own0;
            swo_pc[this_cpu].lockw_own1 = own1;
        }
        if (lock_site == 1) {
            uint32_t pre = swo_diag_us(swo_t0);
            if (pre > swo_pc[this_cpu].pre_max_us) {
                swo_pc[this_cpu].pre_max_us = pre;
            }
            if (pre > 1000) {
                swo_pc[this_cpu].pre_slow++;
            }
        }
    }
#else
    rq_lock_masked(this_cpu);
#endif
    SWITCH_CHECK_CPU(this_cpu, lock_site);  /* #1242 probe; empty unless SWITCH_CHECK */
    SWO_PHASE(this_cpu, SWO_PH_LOCKED, 0);
    /* #1287 W4: the flag as the lock is taken (masked, own CPU). */
    PD_WITNESS_ONLY(int pdw_at_lock = preempt_disabled[this_cpu].v;)

    /*
     * Clean up zombie task from previous schedule cycle.
     * This is safe because we've already switched away from it.
     *
     * State stays TASK_TERMINATED here so tests / external callers that
     * wait for TERMINATED can observe it before the slot is cleared.
     * The picker's TERMINATED/DESTROYED skip (pick_next_task) is the
     * authoritative guard against stale-queue races; the state flip to
     * TASK_DESTROYED happens inside task_destroy once the state check
     * there has passed, making the transition observable only after
     * reclamation has started.
     */
    if (rq->zombie) {
        struct task *zombie = rq->zombie;
        uint32_t zombie_gen = rq->zombie_gen;
        rq->zombie = NULL;
        SLOT_TRACE(ST_ZOMBIE_REAP, zombie, this_cpu, task_current(), zombie_gen);
        rq_unlock_masked(this_cpu);
        irq_restore(flags);             /* destroy with the caller's state */

        /* Destroy outside lock - task_destroy may call pmm.
         *
         * Only if the slot still holds the task recorded below (#1213):
         * the task's owner may already have destroyed it (it saw
         * TERMINATED), and task_create may already have handed the slot
         * to a new task. Before this check the reaper destroyed that new
         * task mid-construction: its TERMINATED check still saw the old
         * occupant's state, it cleared stack_top, and task_create copied
         * the cleared value into context.sp (SP 0 on the next switch). */
#if defined(CONFIG_SWO_DIAG)
        {
            uint32_t z_id = zombie->id;
            uint32_t z_on = zombie->on_cpu;
            uint32_t z_state = (uint32_t)zombie->state;
            uint32_t r_cpu = cpu_id();
            SWO_PHASE(r_cpu, SWO_PH_REAP, z_id);
            uint64_t r0 = timer_get_count();
            (void)task_destroy_gen(zombie, zombie_gen);
            uint64_t us = (timer_get_count() - r0) /
                          (timer_get_frequency() / 1000000U);
            if (us > swo_pc[r_cpu].reap_max_us) {
                swo_pc[r_cpu].reap_max_us = (uint32_t)us;
                swo_pc[r_cpu].reap_max_id = z_id;
            }
            if (us > 1000) {
                swo_pc[r_cpu].reap_slow++;
            }
            if (us > 5000) {
                WARN("swo-diag: zombie reap took %lu us on cpu %u (now %u): "
                     "zombie id=%u state=%u on_cpu=%u at start, irqs %s",
                     (unsigned long)us, r_cpu, cpu_id(), z_id, z_state, z_on,
                     swo_diag_irqs_masked() ? "masked" : "open");
            }
            SWO_PHASE(cpu_id(), SWO_PH_ENTER, 0);
        }
#else
        (void)task_destroy_gen(zombie, zombie_gen);
#endif

        /* Unpinned during the destroy: mask again and re-read the id
         * before touching anything per-CPU (#1242). */
        flags = sched_irq_save();
        this_cpu = cpu_id();
        rq = cpu_rq(this_cpu);
        lock_site = 2;
        goto relock;
    }

    /* this_cpu is pinned (IRQs masked since the read, above), so the task
     * running here is current_task[this_cpu]: read it directly instead of
     * through task_current(), whose own IRQ save/restore (#1505) cost about
     * 3.8 ns per switch on Jetson on this timed path. */
    struct task *current = task_current_on_cpu(this_cpu);
    struct task *next = pick_next_task(this_cpu);
    SLOT_TRACE_ONLY(uint32_t st_state0 = current ? (uint32_t)current->state : 0xFFFF;)

    /* If current task is still running and ready, re-add to queue */
    if (current && current->state == TASK_RUNNING) {
        current->state = TASK_READY;

        /* Re-add to run queue if it's a normal task (not idle) */
        if (current != rq->idle_task) {
            /* Priority-ordered insertion (updates deadline boost) */
            add_to_cpu_queue_locked(current, this_cpu);
        }

        /* Update deadline boost for next candidate too */
        if (rq->head) {
            update_deadline_boost(rq->head);
        }

        /* Re-pick in case queue changed */
        next = pick_next_task(this_cpu);
    }

    /* #1234 (ADR 0008 part 2): never switch in a task whose previous CPU
     * has not released it; run the next ready task, or idle. */
    next = pick_ready_locked(rq, this_cpu, next, current);

    /* Cleared by sched_finish_switch (#1213). In memory before the dequeue, so
     * that if this CPU dies anywhere from here on, the task is on the queue or
     * known to be on the CPU (sched_settle_dead_cpu). No change if next is
     * current. */
    next->on_cpu = this_cpu + 1u;
    RQ_LINK_ORDER();

    /* Remove next from its queue (not always the head after a deferral) */
    if (next != rq->idle_task) {
        if (rq->head == next) {
            rq->head = next->next;
            if (!rq->head) {
                rq->tail = NULL;
            }
            RQ_LINK_ORDER();
            next->next = NULL;
            rq->ready_count--;
        } else {
            (void)remove_from_cpu_queue_locked(next, this_cpu);
        }
    }

    /*
     * No switch needed if same task AND task is not terminated.
     * If the current task is terminated, we MUST switch to a different task.
     */
    if (next == current) {
        SLOT_TRACE_ONLY(
            if (st_state0 != TASK_RUNNING) {
                SLOT_TRACE(ST_PICK_SAME, current, st_state0, 0, 0);
            })
        if (current && (current->state == TASK_TERMINATED ||
                        current->state == TASK_DESTROYED)) {
            rq_unlock_irqrestore(this_cpu, flags);
            panic("schedule: terminated/destroyed task selected as next (CPU %u, task '%s', state=%d)",
                  this_cpu, current->name, (int)current->state);
        }
        if (current) {
            current->state = TASK_RUNNING;
        }
        SWO_PHASE(this_cpu, SWO_PH_NONE, 0);
        PD_WITNESS_EARLY_RET(this_cpu, pdw_at_lock);    /* #1287 W4 */
        rq_unlock_irqrestore(this_cpu, flags);
        RACE_INJECT_POINT(RI_S1_EARLY_RETURN);          /* #1284 forcing */

        /* NOTE: before #1047, tasks on Pi 5 and Jetson ran with DAIF.I=1
         * for life, so pit_ticks only advanced while idle ran. Tasks are
         * now unmasked at entry (task_entry_unmasks_irq), so hardware
         * ticks also land while tasks run. Components should still time
         * out against timer_get_count() rather than pit_ticks, which is a
         * global bumped by every CPU's tick and is not wall time on ARM. */
        return;
    }

    /* Perform context switch */

    SWITCH_CHECK_IN(next, this_cpu);
    next->state = TASK_RUNNING;
    next->switches++;
    sched_diag[this_cpu].switches++;   /* per-CPU, read by bench context (#1394) */
    sched.context_switches++;  /* Racy but acceptable for stats */

    /*
     * If current task is terminated, mark it as zombie for cleanup.
     * It will be destroyed on the next schedule() call after we've
     * safely switched to a different stack.
     */
    if (current && current->state == TASK_TERMINATED) {
        /* current->on_cpu is still 1 here, so no task_destroy can have
         * bumped its generation yet (#1213): this is the generation of
         * the occupant that is exiting. */
        rq->zombie = current;
        rq->zombie_gen = current->generation;
        SLOT_TRACE(ST_ZOMBIE_SET, current, this_cpu, 0, 0);
    }

    task_set_current(next);

    /* #195: record the context switch while the lock is still held
     * so `current` and `next` reflect the committed state. No-op
     * when tracing is disabled. */
    sched_trace_record_switch(this_cpu, current, next);

    /*
     * Disable preemption during the context switch window.
     *
     * Between rq_unlock (which re-enables IRQs) and switch_to completion,
     * a timer IRQ could fire and call scheduler_tick() → schedule().
     * That reentrant schedule() would see stale task_current() (already
     * set to `next`, but we're still on `current`'s stack). The
     * preempt_disabled flag tells scheduler_tick() to skip the
     * schedule() call during this window. The timer still fires and
     * increments tick counters — it just doesn't try to context-switch.
     *
     * Placement: AFTER the task_set_current call is
     * correct because rq_lock_irqsave (above) has already disabled local
     * IRQs, so no timer can deliver between task_set_current and
     * preempt_disabled=1. (SCHED-M1 originally proposed moving this
     * earlier, but the race it targeted does not exist — rq_lock_irqsave
     * already closes the window.)
     */
    PD_STORE(this_cpu, 1, PDW_SITE_SCHED_SET);      /* #1287 W3 */
    SLOT_TRACE(ST_PD_SET, next, this_cpu, cpu_id(), 0);
    steal_pdwin_set_sched(this_cpu);                /* #1216 trace */
    SWO_PHASE(this_cpu, SWO_PH_WINDOW, next->id);

    rq_unlock_irqrestore(this_cpu, flags);

    SWITCH_WINDOW_HOLD(current);    /* R1 test hook; empty unless SWITCH_WINDOW_TEST */
    RACE_INJECT_POINT(RI_S1_WINDOW);    /* #1284 forcing: flag 1, IRQs as the caller's */
    RACE_INJECT_POINT(RI_S2_SWITCH_WINDOW);   /* S2; empty unless RACE_INJECT */

    /* Stack-overflow assertion. Validate the live SP register against
     * `current`'s stack range BEFORE we save it via switch_to.
     *
     * Catches the class of stack overflows that the bottom-of-stack
     * canary (TASK_STACK_CANARY_BYTES, 64 B) misses: a function with
     * a single large stack frame can decrement SP past the canary
     * region in one go, leaving the canary intact while landing the
     * SP inside an adjacent task's stack region. Once that happens
     * the running task starts corrupting its neighbor's frames; the
     * symptom often surfaces much later as a wild fault or a wedge
     * in scheduler bookkeeping, far from the original cause.
     *
     * Bumped STACK_SIZE to 256 KB after a 64 KB stack proved too
     * small for the SLM forward path (Qwen2.5-1.5B Q4_K_M). Keeping
     * this assertion as a permanent guard so a future workload that
     * grows past the new ceiling fails loudly here instead of
     * spelunking through corrupted task state. */
    if (current && current->stack_base && current->stack_top) {
        uint64_t live_sp;
#if defined(PLATFORM_X86_64)
        __asm__ volatile("mov %%rsp, %0" : "=r"(live_sp));
#else
        __asm__ volatile("mov %0, sp"   : "=r"(live_sp));
#endif
        uintptr_t base = (uintptr_t)current->stack_base;
        uintptr_t top  = (uintptr_t)current->stack_top;
        if (live_sp < base || live_sp > top) {
            extern int uart_printf(const char *fmt, ...);
            uart_printf("\nstack overflow: SP is outside current task's stack\n"
                        "  current id=%u name='%s' live_sp=0x%lx but "
                        "stack=[0x%lx..0x%lx)\n"
                        "  next id=%u name='%s'\n",
                        (unsigned int)current->id, current->name,
                        (unsigned long)live_sp,
                        (unsigned long)base, (unsigned long)top,
                        next ? (unsigned int)next->id : 0u,
                        next ? next->name : "(none)");
            panic("stack overflow: refusing to switch_to with SP outside "
                  "current task's [stack_base, stack_top]");
        }
    }

#if !defined(PLATFORM_X86_64)
    /* TTBR0_EL1 management for user-task transitions (#697 PR-3 + PR-4).
     *
     *   user → user / kernel → user: write next's L1.
     *   user → kernel : restore the boot L1 so the outgoing user L1
     *     (which task_destroy may free) is no longer the walker's
     *     active root. Without this, freeing the user L1 corrupts the
     *     active translation tables on the same CPU.
     *   kernel → kernel: leave TTBR0 alone (already boot L1).
     *
     * The runqueue lock is already released here, and IRQs may be open
     * (the caller's DAIF is back). That is safe: TTBR0_EL1 belongs to
     * this CPU and is replaced by a single register write, so there is
     * no half-swapped state; preempt_disabled keeps an IRQ from
     * switching tasks around it; and the handler needs only kernel
     * mappings, which the old and the new L1 both have. */
    if (next->is_user && next->user_l1_pa) {
        vmm_user_addrspace_switch(next->user_l1_pa, next->user_asid);
    } else if (current && current->is_user) {
        vmm_user_addrspace_switch(vmm_boot_l1_pa(), VMM_KERNEL_ASID);
    }
#endif

    SLOT_TRACE(ST_SWITCH, next, SLOT_TRACE_PACK(current), next->context.sp,
               next->context.x19);
    lockdep_switch_out(current);    /* held locks follow the task */
    struct task *prev = switch_to(current, next);
    sched_finish_switch(prev);
    lockdep_switch_in(task_current());
    PD_WITNESS_RESUME();                /* #1287 W1; empty unless PD_WITNESS */
    RACE_INJECT_POINT(RI_S1_RESUME);    /* #1284 forcing: before the CPU id read */

#if !defined(PLATFORM_X86_64)
    SLOT_TRACE_ONLY({
        uint64_t st_sp;
        __asm__ volatile("mov %0, sp" : "=r"(st_sp));
        SLOT_TRACE(ST_SWITCH_RET, task_current(), st_sp, 0, 0);
    })
#endif

    /* Resumed on our stack after being switched back.
     * Re-enable preemption so timer ticks can trigger scheduling.
     *
     * Re-read the CPU (#1229): this task may have been stolen or migrated
     * while it was READY, so it can resume on a different CPU from the
     * one it called schedule() on. this_cpu is the pre-switch id; using it
     * cleared the old CPU's flag (possibly while that CPU was inside its
     * own switch window) and left this CPU's flag at 1, so its ticks
     * stopped preempting and thieves skipped it (#1219 deadlock). */
    uint32_t now_cpu = cpu_id();
    RACE_INJECT_POINT(RI_S1_CLEAR);     /* #1284 forcing: id read, flag still 1 */
    SLOT_TRACE(ST_PD_CLEAR, task_current(), now_cpu, now_cpu, this_cpu);
    PD_STORE(now_cpu, 0, PDW_SITE_SCHED_CLEAR);     /* #1287 W3 */
    PD_WITNESS_EXIT();                  /* #1287 W2; empty unless PD_WITNESS */
    SWO_PHASE(now_cpu, SWO_PH_NONE, 0);
    steal_pdwin_clear(now_cpu);                     /* #1216 trace */
#if defined(SECONDARY_PREEMPT)
    /* Clear any pending reschedule flag set by scheduler_tick while
     * we were mid-switch — we just scheduled, so an immediate re-arm
     * after eret would be redundant. */
    reschedule_pending[now_cpu].v = 0;
#endif
}

/*
 * Yield - voluntarily give up the CPU.
 */
void yield(void)
{
    LOCKDEP_MIGHT_SLEEP("yield");
    schedule();
}

#if defined(ENABLE_BOOT_TESTS)
/* See sched.h. Each entry is written by its own CPU only. */
volatile struct sched_start_probe sched_start_seen[MAX_CPUS];
#endif

/*
 * Start the scheduler on this CPU.
 */
void scheduler_start(uint32_t this_cpu)
{
    struct cpu_runqueue *rq = cpu_rq(this_cpu);

#if defined(ENABLE_BOOT_TESTS)
    sched_start_seen[cpu_id()].arg1 = this_cpu + 1u;
#endif

    if (!sched.initialized) {
        panic("scheduler_start: scheduler not initialized");
    }

    if (this_cpu == 0) {
        INFO("CPU %u: Starting scheduler", this_cpu);
    }

    irq_flags_t flags = rq_lock_irqsave(this_cpu);

    /* Pick first task */
    struct task *first = pick_next_task(this_cpu);
    if (!first) {
        rq_unlock_irqrestore(this_cpu, flags);
        panic("scheduler_start: no tasks to run");
    }

    /* #1234: as in schedule(); this_cpu is a parameter from this CPU's
     * boot context, which cannot move. No current yet. */
    first = pick_ready_locked(rq, this_cpu, first, NULL);
    first->on_cpu = this_cpu + 1u;      /* as in schedule() */
    RQ_LINK_ORDER();

    /* Remove from queue */
    if (first != rq->idle_task) {
        if (rq->head == first) {
            rq->head = first->next;
            if (!rq->head) {
                rq->tail = NULL;
            }
            rq->ready_count--;
        } else {
            (void)remove_from_cpu_queue_locked(first, this_cpu);
        }
    }

#if !defined(PLATFORM_X86_64)
    /* As in schedule(): on a restarted CPU this can be an EL0 task that was
     * kept for it. The CPU came up with the boot L1. */
    if (first->is_user && first->user_l1_pa) {
        vmm_user_addrspace_switch(first->user_l1_pa, first->user_asid);
    }
#endif

    SWITCH_CHECK_IN(first, this_cpu);
    first->state = TASK_RUNNING;
    first->switches++;
    sched_diag[this_cpu].switches++;
    sched.context_switches++;  /* Racy but acceptable for stats */

    task_set_current(first);

    if (this_cpu == 0) {
        INFO("CPU %u: Switching to first task: '%s'", this_cpu, first->name);
    }

    rq_unlock_irqrestore(this_cpu, flags);

    /* Start timer and enable interrupts now that a task is active.
     * Must be done AFTER task_set_current() so that timer IRQ handler
     * can safely call task_current() in schedule(). */
    if (this_cpu == 0) {
        INFO("Starting timer (100 Hz)...");
    }
    timer_start();

    /* Guard against timer re-entrancy during switch_to.
     * The trampoline clears this after context restore. */
    PD_STORE(this_cpu, 1, PDW_SITE_START_SET);      /* #1287 W3 */
    steal_pdwin_set(this_cpu, STEAL_WIN_BOOT);      /* #1216 trace */

    /* Unmask IRQs. If timer fires, scheduler_tick() sees preempt_disabled=1
     * and skips schedule(). Ticks still count for sleep/uptime. */
    if (this_cpu == 0) {
        INFO("Enabling interrupts...");
    }

    /* Unmask IRQs.
     * With SECONDARY_PREEMPT: all CPUs enable here so the first timer
     * tick can arrive while switch_to runs (preempt_disabled is already
     * 1 to suppress re-entrant scheduling during the switch).
     * Without SECONDARY_PREEMPT, secondary CPUs must skip this because
     * a timer IRQ here would follow the broken direct-schedule-from-ISR
     * path. */
#if defined(PLATFORM_X86_64)
    __asm__ volatile("sti" ::: "memory");
#elif defined(PLATFORM_RASPI5) || defined(PLATFORM_JETSON_ORIN_NANO)
    /* Keyed on the platform, as in idle_task_func: the unmask rule is
     * about timer-IRQ delivery, not about where run queues live. */
#if defined(PI5_FIQ_TIMER)
    /* Unmask both I and F — timer arrives as FIQ on this GICv2. */
    __asm__ volatile("msr daifclr, #0x3" ::: "memory");
    __asm__ volatile("isb" ::: "memory");
#elif defined(SECONDARY_PREEMPT)
    __asm__ volatile("msr daifclr, #0x2" ::: "memory");
    __asm__ volatile("isb" ::: "memory");
#else
    if (this_cpu == 0) {
        __asm__ volatile("msr daifclr, #0x2" ::: "memory");
        __asm__ volatile("isb" ::: "memory");
    }
    /* Secondary CPUs: idle_task_func does daifclr in its loop */
#endif
#else
    __asm__ volatile("msr daifclr, #0x2" ::: "memory");
    __asm__ volatile("isb" ::: "memory");
#endif

    /* Debug: mark that we reached pre-switch point */
    sched_diag[this_cpu].idle_loops = 0xAAAA;

    /* Switch to first task (NULL = no previous context to save).
     * switch_to never returns — it jumps to task_entry_wrapper.
     * The trampoline clears preempt_disabled[this_cpu]. */
    SLOT_TRACE(ST_SWITCH, first, SLOT_TRACE_PACK(NULL), first->context.sp,
               first->context.x19);
#if defined(ENABLE_BOOT_TESTS)
    sched_start_seen[cpu_id()].switched = 1;
#endif
    switch_to(NULL, first);

    /* Should never reach here */
    panic("scheduler_start: switch_to returned!");
}

/*
 * Timer tick handler (called from interrupt).
 */
void scheduler_tick(void)
{
    uint32_t cpu = cpu_id();

    /* Wake any task whose sleep deadline has passed (#319). Cheap walk
     * of a global list; bounded by MAX_TASKS. task_wake_sleepers only
     * flips state back to TASK_READY and calls scheduler_add_task — it
     * does NOT schedule itself, so calling it during the preempt-
     * disabled window below is safe. Placed here (before the
     * preempt_disabled short-circuit at the next block) so sleepers
     * still wake even while this CPU is mid-context-switch. The
     * in_tick marks label the wakes it causes in the #1396 wake-source
     * trace (bench idle-wakes); neither call schedules. */
    smp_wake_in_tick_set(cpu, 1);
    task_wake_sleepers();
    smp_wake_in_tick_set(cpu, 0);

    /* Always count ticks (used by sleep_ms, uptime, benchmarks) */
    sched.timer_ticks++;
    sched_diag[cpu].tick++;

#ifdef CONFIG_AI_SCHEDULER
    /* Per-CPU utilization tracking */
    {
        struct cpu_runqueue *rq = cpu_rq(cpu);
        rq->total_ticks++;
        /* Tick handler: IRQs masked on this CPU, cpu is its id. */
        struct task *cur = task_current_on_cpu(cpu);
        if (task_counts_as_running(cur)) {
            rq->running_ticks++;
        }
    }

    /* Update top-8 task cache periodically (CPU 0 only) */
    if (cpu == 0 && (sched.timer_ticks % AI_TOP_TASKS_UPDATE_INTERVAL) == 0) {
        ai_update_top_tasks();
    }

#if !defined(PLATFORM_X86_64)
    /* Per-CPU cache_pressure sample (#872). Updates this CPU's slot in
     * `pmu_cache_pressure_q16_per_cpu[]`, which `ai_state.c` reads to
     * fill the state-vector cache_pressure feature. No-op on a CPU
     * where the PMU is not yet enabled. */
    pmu_sample_cache_pressure();
#endif
#endif

    /* Policy tick callback (stats collection, rebalancing).
     *
     * Contract: tick() MUST NOT call schedule() directly. The cooperative-
     * preemption path (coop_preempt_maybe_tick) invokes scheduler_tick()
     * from inside schedule() with preempt_disabled[cpu] = 1; a tick
     * callback that re-entered schedule() would either deadlock on
     * rq_lock or run with stale current/next state. Policies should
     * publish work via scheduler_add_task* and let the next preemption
     * point pick it up. */
    if (active_policy && active_policy->tick) {
        smp_wake_in_tick_set(cpu, 1);
        active_policy->tick(cpu);
        smp_wake_in_tick_set(cpu, 0);
    }

    /* Skip preemption if a context switch is in progress on this CPU.
     * schedule() sets preempt_disabled between rq_unlock and switch_to
     * completion. Calling schedule() here would corrupt state because
     * task_set_current(next) has already been called but the actual
     * stack switch hasn't happened yet. */
    slot_trace_pd_tick(cpu, preempt_disabled[cpu].v);
#if defined(ENABLE_BOOT_TESTS)
    if (sched_start_seen[cpu].first_tick_pd1 == 0) {
        sched_start_seen[cpu].first_tick_pd1 = (uint32_t)preempt_disabled[cpu].v + 1u;
    }
#endif
    if (preempt_disabled[cpu].v) {
        return;
    }

#if defined(SECONDARY_PREEMPT)
    /* Defer the schedule() call to the exception return. Calling switch_to()
     * from inside the timer ISR hangs on real ARM64 hardware because the
     * abandoned exception frame's SPSR_EL1/ELR_EL1 are never `eret`-ed back.
     * Kernel code: el1_irq arms the ELR trampoline just before restore_regs
     * (maybe_arm_resched_trampoline) and schedule() runs in task context.
     * EL0 code: el0_irq calls preempt_el0_irq_exit(), preempt.c (#1673). */
    reschedule_pending[cpu].v = 1;
#else
    /* Preempt current task */
    schedule();
#endif
}

/*
 * Get scheduler statistics.
 *
 * Note: Stats are read without locking (racy but acceptable).
 * This avoids lock contention for frequent stats queries.
 */
void scheduler_get_stats(struct sched_stats *stats)
{
    if (!stats) return;

    /* Read global stats (racy but acceptable for diagnostics) */
    stats->task_count = sched.task_count;
    stats->context_switches = sched.context_switches;
    stats->timer_ticks = sched.timer_ticks;

    /* Sum ready counts from all CPUs */
    stats->ready_count = 0;
    for (uint32_t i = 0; i < cpu_count; i++) {
        stats->ready_count += cpu_rq(i)->ready_count;
    }
}

/*
 * Dump scheduler state for debugging.
 *
 * Locks each CPU queue individually while dumping it.
 */
void scheduler_dump(void)
{
    /* Print global stats (racy but acceptable for debug output) */
    uart_puts("\nScheduler State:\n");
    uart_printf("  Initialized:      %s\n", sched.initialized ? "yes" : "no");
    uart_printf("  Task count:       %u\n", sched.task_count);
    uart_printf("  Context switches: %lu\n", sched.context_switches);
    uart_printf("  Timer ticks:      %lu\n", sched.timer_ticks);

    struct task *current = task_current();
    if (current) {
        uart_printf("  Current task:     '%s' (id=%u, cpu=%u)\n",
                    current->name, current->id, cpu_id());
    }

    /* Dump per-CPU run queues (lock each individually) */
    for (uint32_t i = 0; i < cpu_count; i++) {
        struct cpu_runqueue *rq = cpu_rq(i);
        /* The list below is printed under the lock. For a CPU that is not
         * running that could take long enough for a waiter to count the lock
         * as lost (RQ_DEAD_LOCK_MS), so only its length is shown. */
        irq_flags_t flags = irq_save();
        if (!cpu_is_online(i) || !rq_lock_remote(i)) {
            irq_restore(flags);
            uart_printf("  CPU %u queue (%u): (CPU not running)\n", i,
                        rq->ready_count);
            continue;
        }

        uart_printf("  CPU %u queue (%u): ", i, rq->ready_count);

        if (rq->head) {
            struct task *t = rq->head;
            while (t) {
                uart_printf("%s[p%u]", t->name, t->effective_priority);
                if (t->next) uart_puts(" -> ");
                t = t->next;
            }
            uart_puts("\n");
        } else {
            uart_puts("(empty)\n");
        }

        rq_unlock_irqrestore(i, flags);
    }
}

/*
 * Isolate a core from general scheduling.
 *
 * Isolated cores only run tasks that are explicitly pinned to them
 * via cpu_affinity. Tasks with CPU_AFFINITY_ANY will not be placed
 * on isolated cores.
 *
 * Additionally, SPIs (Shared Peripheral Interrupts) are routed away
 * from isolated cores to minimize interrupt interference. Timer IRQs
 * (PPIs) are unaffected - each CPU still gets its own timer interrupt
 * for scheduler preemption.
 *
 * Use for real-time or latency-sensitive workloads that need
 * dedicated CPU time without interference from other tasks.
 *
 * @cpu: CPU ID to isolate
 *
 * Returns: 0 on success, -1 if invalid CPU
 */
int sched_isolate_core(uint32_t cpu)
{
    if (cpu >= cpu_count) {
        return -1;
    }

    /* Cannot isolate CPU 0 (boot CPU runs system tasks) */
    if (cpu == 0) {
        WARN("Cannot isolate CPU 0 (boot CPU)");
        return -1;
    }

    sched.isolated_cores |= (1U << cpu);

    /* Route SPIs away from this CPU to minimize interrupt interference.
     * Timer IRQs (PPIs) are unaffected - still needed for preemption. */
    gic_exclude_cpu_from_spis(cpu);

    INFO("CPU %u: isolated from general scheduling (SPIs excluded)", cpu);
    return 0;
}

/*
 * Remove core isolation.
 *
 * Restores SPI routing to include this CPU and returns it to the
 * general scheduling pool.
 *
 * @cpu: CPU ID to un-isolate
 *
 * Returns: 0 on success, -1 if invalid CPU
 */
int sched_unisolate_core(uint32_t cpu)
{
    if (cpu >= cpu_count) {
        return -1;
    }

    sched.isolated_cores &= ~(1U << cpu);

    /* Restore SPI routing to this CPU */
    gic_include_cpu_in_spis(cpu);

    INFO("CPU %u: returned to general scheduling (SPIs restored)", cpu);
    return 0;
}

/*
 * Check if a core is isolated.
 *
 * @cpu: CPU ID to check
 *
 * Returns: 1 if isolated, 0 if not (or invalid CPU)
 */
int sched_is_core_isolated(uint32_t cpu)
{
    if (cpu >= cpu_count) {
        return 0;
    }
    return (sched.isolated_cores & (1U << cpu)) != 0;
}

/*
 * Get the bitmask of isolated cores.
 */
uint32_t sched_get_isolated_cores(void)
{
    return sched.isolated_cores;
}

/*
 * Set task CPU affinity.
 *
 * If the task is currently in a run queue, it will be migrated
 * to the new target CPU.
 */
int sched_set_task_affinity(struct task *task, uint32_t cpu)
{
    if (!task) {
        return -1;
    }

    /* Validate CPU (CPU_AFFINITY_ANY is a special value) */
    if (cpu != CPU_AFFINITY_ANY && !cpu_is_online(cpu)) {
        return -1;
    }

    uint32_t old_affinity = task->cpu_affinity;
    task->cpu_affinity = cpu;

    /*
     * If affinity changed and task is ready, migrate to appropriate CPU.
     * Running tasks will be placed correctly on next schedule().
     */
    if (task->state == TASK_READY && old_affinity != cpu) {
        uint32_t target;
        if (cpu == CPU_AFFINITY_ANY) {
            target = running_cpu_for(task, active_policy->assign_cpu(task));
        } else {
            target = cpu;
        }

        /* sched_migrate_task returns 1 when the task is between another
         * mover's dequeue and enqueue (a steal, rebalance or wake in
         * flight): retry so that, once it lands on that mover's CPU, it is
         * moved on to the CPU it is now pinned to instead of staying where
         * the mover put it. Bounded in time (critic r2 defect 4: 64 bare
         * `yield` instructions ended long before a mover could finish):
         * up to SCHED_AFFINITY_TRANSIT_US, then return 1 so the caller
         * knows the task was not moved (the affinity itself is recorded).
         * The time is read before each attempt, so the last one starts after
         * the limit: a caller held up between attempts must not give up on
         * a task that has landed meanwhile (#1731). */
        uint64_t t0 = timer_get_count();
        uint64_t span = timer_get_frequency() *
                        (uint64_t)SCHED_AFFINITY_TRANSIT_US / 1000000u;
        bool unqueued = false;
        uint32_t backoff = TASK_INSPECT_BACKOFF_MIN;
        for (;;) {
            bool last = timer_get_count() - t0 > span;
            if (task->state != TASK_READY ||
                migrate_task(task, target, &unqueued) != 1) {
                break;
            }
            if (unqueued) {
                /* Created (or held) READY and not queued yet: its owner's
                 * enqueue places it by the affinity just recorded
                 * (test_set_affinity_updates_field). */
                return 0;
            }
            if (last) {
                return 1;
            }
            /* migrate_task took wait_lock (task_wait_lock_inspect): back
             * off before the next attempt (task_wait_quiesce). */
            task_inspect_backoff(&backoff);
        }
    }

    return 0;
}

#if defined(CONFIG_SWO_DIAG)
/* ============================================================================
 * SWO_DIAG (#1262): scheduler state dump for a task that is READY but not
 * run. Debug only (SWO_DIAG=ON); with the option off nothing here is built.
 *
 * The state is read without locks into a static snapshot first and printed
 * afterwards, so the UART time of the dump does not change what it shows.
 * The queue walks are racy and bounded by 2 * MAX_TASKS steps. A second
 * call prints the per-CPU counter deltas since the previous call.
 * ============================================================================ */

#define SWO_DIAG_QIDS   8

struct swo_diag_cpu {
    uint32_t cur_id, cur_state, cur_on_cpu, cur_is_idle;
    uint32_t wait_id, wait_on_cpu, has_wait;
    uint32_t ready_count, qlen, qids[SWO_DIAG_QIDS];
    uint32_t zombie_id, has_zombie;
    int      pd;
    uint32_t tick, sched, idle, picked, defer;
    uint32_t lock_word;
    uint32_t phase, phase_arg, phase_age_us;
    uint32_t reap_max_us, reap_max_id, reap_slow;
};

struct swo_diag_where {
    uint32_t q_cpu, q_pos, waited_by, current_of;
};

static struct swo_diag_cpu swo_diag_now[MAX_CPUS];
static struct swo_diag_cpu swo_diag_prev[MAX_CPUS];
static struct swo_diag_where swo_diag_where[32];
static bool swo_diag_have_prev;
static volatile uint32_t swo_diag_mig_total;
static volatile uint32_t swo_diag_mig_printed;
static volatile uint64_t swo_diag_mig_window;

/* "Cannot migrate running task": every event is counted; at most 4 lines
 * per 100 ms are printed, with the id and the CPUs involved. */
static void swo_diag_migrate_running(struct task *task, uint32_t target_cpu)
{
    uint32_t total = __atomic_add_fetch(&swo_diag_mig_total, 1, __ATOMIC_RELAXED);
    uint64_t now = timer_get_count();
    uint64_t f = timer_get_frequency();
    if (now - swo_diag_mig_window > f / 10) {
        swo_diag_mig_window = now;
        swo_diag_mig_printed = 0;
    }
    if (__atomic_fetch_add(&swo_diag_mig_printed, 1, __ATOMIC_RELAXED) >= 4) {
        return;
    }
    uint32_t cur_on = 0xFF;
    for (uint32_t c = 0; c < cpu_count; c++) {
        if (task_current_on_cpu(c) == task) {
            cur_on = c;
        }
    }
    WARN("Cannot migrate running task '%s' id=%u by_cpu=%u target=%u "
         "assigned=%u aff=%u on_cpu=%u current_of=%u total=%u",
         task->name, task->id, cpu_id(), target_cpu, task->assigned_cpu,
         task->cpu_affinity, task->on_cpu, cur_on, total);
}

void sched_swo_diag_dump(const char *tag, struct task *const *tasks, uint32_t n)
{
    uint64_t t_snap = timer_get_count();
    struct swo_diag_where *where = swo_diag_where;

    if (n > 32) {
        n = 32;
    }
    /* Read everything before anything is printed. */
    for (uint32_t c = 0; c < cpu_count; c++) {
        struct swo_diag_cpu *d = &swo_diag_now[c];
        struct cpu_runqueue *rq = cpu_rq(c);
        struct task *cur = task_current_on_cpu(c);
        struct task *w = __atomic_load_n(&switch_in_waiting[c].v, __ATOMIC_RELAXED);
        struct task *z = rq->zombie;
        d->cur_id = cur ? cur->id : 0;
        d->cur_state = cur ? (uint32_t)cur->state : 0xFF;
        d->cur_on_cpu = cur ? cur->on_cpu : 0xFF;
        d->cur_is_idle = cur == rq->idle_task;
        d->has_wait = w != NULL;
        d->wait_id = w ? w->id : 0;
        d->wait_on_cpu = w ? w->on_cpu : 0xFF;
        d->has_zombie = z != NULL;
        d->zombie_id = z ? z->id : 0;
        d->ready_count = rq->ready_count;
        d->pd = preempt_disabled[c].v;
        d->tick = sched_diag[c].tick;
        d->sched = sched_diag[c].schedule;
        d->idle = sched_diag[c].idle_loops;
        d->picked = sched_diag[c].picked;
        d->defer = sched_diag[c].switch_defer;
        d->lock_word = SPINLOCK_AT(rq_lock, c)->lock;
        d->phase = swo_pc[c].phase;
        d->phase_arg = swo_pc[c].phase_arg;
        d->phase_age_us = (uint32_t)((t_snap - swo_pc[c].phase_t) /
                                     (timer_get_frequency() / 1000000U));
        d->reap_max_us = swo_pc[c].reap_max_us;
        d->reap_max_id = swo_pc[c].reap_max_id;
        d->reap_slow = swo_pc[c].reap_slow;
        d->qlen = 0;
        uint32_t steps = 0;
        for (struct task *t = rq->head; t && steps < 2 * MAX_TASKS;
             t = t->next, steps++) {
            if (d->qlen < SWO_DIAG_QIDS) {
                d->qids[d->qlen] = t->id;
            }
            d->qlen++;
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        struct task *t = tasks[i];
        where[i].q_cpu = where[i].waited_by = where[i].current_of = 0xFF;
        where[i].q_pos = 0;
        for (uint32_t c = 0; c < cpu_count; c++) {
            uint32_t pos = 0;
            for (struct task *q = cpu_rq(c)->head; q && pos < 2 * MAX_TASKS;
                 q = q->next, pos++) {
                if (q == t) {
                    where[i].q_cpu = c;
                    where[i].q_pos = pos;
                    break;
                }
            }
            if (__atomic_load_n(&switch_in_waiting[c].v, __ATOMIC_RELAXED) == t) {
                where[i].waited_by = c;
            }
            if (task_current_on_cpu(c) == t) {
                where[i].current_of = c;
            }
        }
    }

    uint64_t f = timer_get_frequency();
    uart_printf("  swo-diag %s: t=%lu us by_cpu=%u migrate_running_total=%u "
                "(255 = none; phase 0 out of schedule, 1 entered, 2 reaping "
                "zombie arg, 3 rq locked, 4 switch window to arg, 5 task_exit "
                "arg, 6 task_exit arg into schedule)\n", tag,
                (unsigned long)(t_snap / (f / 1000000U)), cpu_id(),
                swo_diag_mig_total);
    for (uint32_t i = 0; i < n; i++) {
        struct task *t = tasks[i];
        uart_printf("  swo-diag task id=%u '%s' state=%u on_cpu=%u assigned=%u "
                    "aff=%u flags=0x%x wake_time=%lu prio=%u eff=%u | "
                    "on_rq_of=%u pos=%u switch_in_waiting_of=%u current_of=%u\n",
                    t->id, t->name, (unsigned)t->state, t->on_cpu,
                    t->assigned_cpu, t->cpu_affinity, (unsigned)t->flags,
                    (unsigned long)t->wake_time_ns, (unsigned)t->priority,
                    (unsigned)t->effective_priority, where[i].q_cpu,
                    where[i].q_pos, where[i].waited_by, where[i].current_of);
    }
    for (uint32_t c = 0; c < cpu_count; c++) {
        struct swo_diag_cpu *d = &swo_diag_now[c];
        struct swo_diag_cpu *p = &swo_diag_prev[c];
        uart_printf("  swo-diag cpu%u: current id=%u%s state=%u on_cpu=%u | "
                    "switch_in_waiting=%s id=%u on_cpu=%u | pd=%d rq_lock=0x%x "
                    "zombie=%u ready=%u qlen=%u q=[",
                    c, d->cur_id, d->cur_is_idle ? "(idle)" : "", d->cur_state,
                    d->cur_on_cpu, d->has_wait ? "SET" : "NULL", d->wait_id,
                    d->wait_on_cpu, d->pd, d->lock_word,
                    d->has_zombie ? d->zombie_id : 0, d->ready_count, d->qlen);
        for (uint32_t k = 0; k < d->qlen && k < SWO_DIAG_QIDS; k++) {
            uart_printf("%s%u", k ? "," : "", d->qids[k]);
        }
        uart_printf("] | phase=%u arg=%u age=%u us | reap max=%u us (id %u) "
                    "over1ms=%u",
                    d->phase, d->phase_arg, d->phase_age_us, d->reap_max_us,
                    d->reap_max_id, d->reap_slow);
        uart_printf(" | tick=%u sched=%u idle=%u picked=%u defer=%u",
                    d->tick, d->sched, d->idle, d->picked, d->defer);
        if (swo_diag_have_prev) {
            uart_printf(" | delta tick=%u sched=%u idle=%u picked=%u defer=%u",
                        d->tick - p->tick, d->sched - p->sched,
                        d->idle - p->idle, d->picked - p->picked,
                        d->defer - p->defer);
        }
        uart_printf("\n");
        *p = *d;
    }
    swo_diag_have_prev = true;
}

/* One line with every CPU's schedule() prelude maxima since the last call,
 * printed only if some prelude took over min_us; always resets. */
void sched_swo_diag_prelude_report(const char *tag, uint32_t min_us)
{
    uint32_t pre[MAX_CPUS], st[MAX_CPUS], pr[MAX_CPUS], lw[MAX_CPUS], sl[MAX_CPUS];
    bool any = false;
    for (uint32_t c = 0; c < cpu_count; c++) {
        pre[c] = swo_pc[c].pre_max_us;
        st[c] = swo_pc[c].steal_max_us;
        pr[c] = swo_pc[c].steal_max_probes;
        lw[c] = swo_pc[c].lockw_max_us;
        sl[c] = swo_pc[c].pre_slow;
        swo_pc[c].pre_max_us = 0;
        swo_pc[c].steal_max_us = 0;
        swo_pc[c].steal_max_probes = 0;
        swo_pc[c].lockw_max_us = 0;
        swo_pc[c].pre_slow = 0;
        if (pre[c] > min_us || lw[c] > min_us) {
            any = true;
        }
    }
    if (!any) {
        return;
    }
    uart_printf("  swo-diag prelude %s (max us entry-to-rq-lock / steal(probes) "
                "/ rq-lock wait / preludes over 1 ms):", tag);
    for (uint32_t c = 0; c < cpu_count; c++) {
        uart_printf(" cpu%u %u/%u(%u)/%u/%u", c, pre[c], st[c], pr[c], lw[c], sl[c]);
    }
    uart_printf("\n");
    for (uint32_t c = 0; c < cpu_count; c++) {
        if (lw[c] > min_us) {
            uint32_t o0 = swo_pc[c].lockw_own0, o1 = swo_pc[c].lockw_own1;
            uart_printf("  swo-diag lockwait cpu%u: %u us, %u failed try-locks, "
                        "lock word at start %u, owner at start cpu%d line %u, "
                        "owner at 1 ms cpu%d line %u (cpu-1 = none recorded)\n",
                        c, lw[c], swo_pc[c].lockw_spins,
                        swo_pc[c].lockw_word0, (int)(o0 & 0xFF) - 1, o0 >> 8,
                        (int)(o1 & 0xFF) - 1, o1 >> 8);
        }
    }
}
#endif /* CONFIG_SWO_DIAG */

#if defined(ENABLE_BOOT_TESTS)
/* Test hook (#1263): the padded per-CPU arrays that are static to this
 * file, for test_percpu_layout.c. */
size_t sched_percpu_layout(const struct percpu_layout_ent **tab)
{
    static const struct percpu_layout_ent ents[] = {
        PERCPU_LAYOUT_ENT(rq_lock),
        PERCPU_LAYOUT_ENT(sched.cpu_fallback),
        PERCPU_LAYOUT_ENT(switch_in_waiting),
        PERCPU_LAYOUT_ENT(coop_last_tick_cntpct),
#if CONFIG_WORK_STEALING
        PERCPU_LAYOUT_ENT(steal_deque_lock),
        PERCPU_LAYOUT_ENT(cpu_steal_deques),
        PERCPU_LAYOUT_ENT(steal_trace),
        PERCPU_LAYOUT_ENT(steal_trace_dq),
        PERCPU_LAYOUT_ENT(steal_pdwin),
#endif
#if defined(CONFIG_SWO_DIAG)
        PERCPU_LAYOUT_ENT(swo_rq_owner),
        PERCPU_LAYOUT_ENT(swo_pc),
#endif
    };
    *tab = ents;
    return sizeof(ents) / sizeof(ents[0]);
}
#endif /* ENABLE_BOOT_TESTS */
