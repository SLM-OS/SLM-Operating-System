/*
 * cpu_par.c — split a loop over the CPUs (#1170). See cpu_par.h for the API
 * and the contract of a loop function.
 *
 * One pool, one owner at a time, one loop at a time. The owner posts the
 * loop to its workers and works too; everybody takes chunks from one atomic
 * counter, so a lane that is slow, preempted or late takes fewer of them.
 *
 * Each worker has one state word:
 *
 *   PARKED    no step is open: sleep now
 *   IDLE      a step is open: wait a little, then sleep
 *   POSTED    a loop is there and the worker has not started
 *   RUNNING   the worker is in the loop
 *
 *   post     owner   PARKED or IDLE -> POSTED, then wake it if it sleeps
 *   start    worker  POSTED -> RUNNING   (compare-and-swap)
 *   revoke   owner   POSTED -> IDLE      (compare-and-swap)
 *   finish   worker  RUNNING -> IDLE
 *   park     owner   IDLE -> PARKED, at the end of the step
 *
 * So a worker reads the job and the memory behind it only while it is
 * RUNNING, and cpu_par_for() returns only when no worker is POSTED or
 * RUNNING. That is the whole lifetime argument: after the return the caller
 * may free or reuse everything.
 *
 * A worker that never finishes. The owner waits for a RUNNING worker as long
 * as it might run again: preempted, slow or descheduled for seconds, it
 * still finishes, and giving up on it would let it write into memory that is
 * no longer the loop's. The owner stops waiting only on proof that the task
 * can never execute again (task_never_runs):
 *   - its slot was reclaimed (the generation moved on), which happens only
 *     after its CPU switched away from it for good;
 *   - it is TERMINATED and on no CPU: no scheduler path picks it, and on_cpu
 *     was cleared after its last instruction (sched_finish_switch), with a
 *     release that also makes its writes visible;
 *   - it was the current task of a CPU that stopped: a fatal exception or
 *     panic(), which mask IRQs, dump and never return (fault_dump_end). Its
 *     registers exist only there and were never saved to its context. A Pi 5
 *     CPU is started again from its idle task, and by then the supervisor has
 *     ended the task, which is the proof above (sched_settle_dead_cpu);
 *   - workers only (worker_never_runs): it is TERMINATED and its CPU stopped,
 *     whatever on_cpu says. No CPU picks it, and the only one that can have
 *     been running it has stopped. on_cpu stays set if the CPU stopped inside
 *     schedule(), with the next task already current (the stack-overflow
 *     panic), until the supervisor clears it before it starts the CPU again.
 *     It would not hold for an owner, which can be on another CPU.
 * A worker that was READY on a CPU that stopped is none of these: work
 * could still move it. The owner kills it, which takes it off its queue,
 * and then has the second or the last proof.
 * With the worker lost, the chunk it had is unknown, so the owner waits for
 * the others and does the whole loop again itself. A loop function writes
 * the same bytes however often it runs (cpu_par.h), so the result is the
 * same as without the loss.
 * A CPU that hangs without a fatal exception gives no proof: the owner
 * waits, yielding, and the rest of the system goes on. If a CPU stops while
 * it holds its own run queue's lock, the kill above waits for it once, for a
 * bounded time, and then ends the worker without it (rq_lock_remote, sched.c).
 *
 * A CPU that was restarted (Pi 5, cpu_supervisor.c) is used again from the
 * moment it reports itself: cpu_par_cpu_back(). A worker that was asleep when
 * the CPU stopped goes on; for one that was lost the next step makes a new one.
 *
 * `kill` and Lua's slm.task_kill of a worker: it is in a kill-deferred
 * section (kill_defer.h) from before it takes a loop until after it finished,
 * so the kill waits for that chunk and nothing is lost. A chunk that takes
 * longer than the kill waits (5 s, #1641) is lost with the worker and done
 * again. The worker is created again when the next step needs it.
 *
 * A killed prompt ends between two steps, with the pool free (#1636). One
 * that does not get there in time is stopped by force (#1641), perhaps in
 * mid-loop because a worker does not finish. Like any owner that is
 * terminated raw it leaves the pool claimed and its workers running. They use
 * only the job copy in the pool and what it points to, which is not on the
 * owner's stack (contract) and which nobody frees: a task that is stopped
 * runs no destructor, and the recovery (rust_slm_recover_killed()) gives back
 * locks, not memory. The exception is a model's weights, which `slm unload`
 * frees, also with that prompt's registry lock recovered: it calls
 * cpu_par_stop_dead_loop() first and keeps the pages if a worker is still
 * reading them. That, or the next begin, whichever comes first, finds the
 * owner gone, stops its loop after the chunks in progress, waits for the
 * workers and takes the pool over. Until then the pool stays claimed and the
 * workers finish that one loop. The wait in begin is bounded too: if a worker
 * never finishes, the loops of later callers run on their own CPU.
 *
 * While a task waits for a dead owner's workers, pool_owner holds that task
 * with PAR_TAKEOVER set, so that "the owner is alive" alone never passes for
 * "no worker of a dead owner is left".
 *
 * Where the workers run. One pinned to each secondary CPU, none on CPU 0,
 * where net_pump and the shells live. Pinned tasks are never stolen or
 * rebalanced. The CPU the owner is on is skipped when it claims the pool, as
 * are CPUs that are offline, isolated (sched_isolate_core) or stopped by a
 * fault. An unpinned owner can move during a step. Then its old CPU has no
 * worker for the rest of the step, and the worker of its new CPU gets no
 * more posts while the owner is there (checked at every post). One that is
 * already RUNNING there shares the CPU with the owner, which sleeps when the
 * wait gets long, so that worker runs whatever the two priorities are.
 *
 * Waiting. Loops in a step are microseconds apart, a wake costs more than
 * that, so a worker stays awake for PAR_AWAKE_US after its last loop and
 * calls yield() while it waits. Outside a step it sleeps: no worker is awake
 * between prompts. In a long step a task of lower priority on the worker's CPU
 * would never run, so when that CPU has not reached its idle loop for
 * PAR_NAP_MS the worker sleeps for a tick. (The Pi 5 supervisor no longer
 * needs this: it does not take a busy CPU for dead, #1686.)
 *
 * IRQs masked: the owner runs its loops alone, since it could neither yield
 * nor sleep in the join.
 */

#include "cpu_par.h"

#include "arch.h"
#include "cacheline.h"
#include "debug.h"
#include "fault_dump.h"
#include "kill_defer.h"
#include "race_points_s3.h"
#include "sched.h"
#include "sched_diag.h"
#include "smp.h"
#include "task.h"
#include "timer.h"
#include <string.h>

/* A worker with nothing to do stays awake this long within a step. Longer
 * than the serial work between two loops, so that only a really long gap
 * costs a wake. */
#define PAR_AWAKE_US    500u
/* It calls yield() this often meanwhile, for other tasks of its CPU. */
#define PAR_YIELD_US    50u
/* See "Waiting" above. */
#define PAR_NAP_MS      500u
/* A sleeping worker is woken by a post; this only bounds the sleep. */
#define PAR_SLEEP_MS    60000u
/* The owner in the join: spins, then yields, then sleeps between looks. */
#define PAR_JOIN_SPIN_US    20u
#define PAR_JOIN_YIELD_US   2000u
/* Between two tries to kill a worker stranded on a stopped CPU. */
#define PAR_KILL_RETRY_MS   5000u
/* After a worker could not be created. Each try prints the allocator's own
 * error lines, and a step is one token. */
#define PAR_SPAWN_RETRY_MS  2000u
/* cpu_par_begin() waits this long, once, for a dead owner's workers. */
#define PAR_TAKEOVER_MS     1000u

enum par_state {
    PAR_PARKED = 0,
    PAR_IDLE,
    PAR_POSTED,
    PAR_RUNNING,
};

/* A task slot and its generation in one word; 0 is no task. */
typedef uint64_t par_id_t;

struct par_worker {
    /* Written by the owner of the pool and the worker. */
    uint32_t state;             /* enum par_state */
    uint32_t asleep;            /* 1: asleep or about to be; taken by a waker */
    uint32_t lane;              /* for the posted loop */
    par_id_t id;                /* the worker task; 0: none. Owner only */
    uint64_t kill_tried;        /* when join_worker() did; 0: never. Owner only */
    /* Written by the worker only. */
    uint64_t run_ticks CACHE_LINE_ALIGNED;
    uint64_t wait_ticks;
    uint64_t chunks;
    uint32_t naps;
} CACHE_LINE_ALIGNED;
CACHE_LINE_ASSERT_PADDED(struct par_worker);

static struct par_worker workers[MAX_CPUS];     /* [0] stays unused */

/* The loop. Written by the owner while no worker is POSTED or RUNNING. */
static struct {
    cpu_par_fn fn;
    uint32_t n;
    uint32_t chunk;
    uint32_t chunks;
    _Alignas(16) uint8_t ctx[CPU_PAR_CTX_MAX];
    /* Written by every lane. */
    uint32_t next CACHE_LINE_ALIGNED;       /* the next chunk to hand out */
    uint32_t failed;
} job CACHE_LINE_ALIGNED;

/* Set in pool_owner: the owner still waits for the workers of a dead one.
 * Free in a par_id_t, whose low half is a slot number. */
#define PAR_TAKEOVER    0x80000000u
_Static_assert(MAX_TASKS < PAR_TAKEOVER, "a slot number must leave the bit free");

static par_id_t pool_owner CACHE_LINE_ALIGNED;  /* 0: free */

/* The owner's; nobody else touches it while the pool is claimed. */
static struct {
    uint32_t depth;
    uint32_t lanes;             /* with the owner's */
    uint32_t cpu[MAX_CPUS];     /* lane -> CPU, from lane 1 */
    bool ready;                 /* this step has made sure the workers exist */
    bool in_loop;
    uint64_t begun;
} step CACHE_LINE_ALIGNED;

/* CPUs that stopped after a fault and are not back, and the task each was
 * running. */
static uint32_t lost_cpus;
static par_id_t lost_task[MAX_CPUS];
/* The same from cpu_par_cpu_lost_unread(): slot number + 1, no generation. */
static uint32_t lost_slot[MAX_CPUS];

static uint32_t wait_mode;      /* enum cpu_par_wait */
static bool spawn_failing;      /* owner only: warn when it starts */
static uint64_t spawn_failed_at;
/* A dead owner whose workers cpu_par_begin() has waited for in vain. */
static par_id_t stuck_owner;

/* Owner only, but `busy`, which the refused task counts. */
static struct {
    uint32_t steps, busy, loops, revoked, lost, spawned, spawn_failures, reclaimed, wakes;
    uint64_t chunks, step_ticks, join_ticks;
} stats;

static inline void relax(void)
{
#if defined(PLATFORM_X86_64)
    __asm__ volatile("pause" ::: "memory");
#else
    __asm__ volatile("yield" ::: "memory");
#endif
}

static inline uint64_t us_to_ticks(uint64_t us)
{
    return us * timer_get_frequency() / 1000000u;
}

static uint64_t ticks_to_ns(uint64_t ticks)
{
    const uint64_t f = timer_get_frequency();
    if (f == 0) {
        return 0;
    }
    return ticks / f * 1000000000u + ticks % f * 1000000000u / f;
}

#define STAT_ADD(field, v)  __atomic_fetch_add(&(field), (v), __ATOMIC_RELAXED)
#define STAT_GET(field)     __atomic_load_n(&(field), __ATOMIC_RELAXED)
#define STAT_ZERO(field)    __atomic_store_n(&(field), 0u, __ATOMIC_RELAXED)

#if defined(ENABLE_BOOT_TESTS)
static uint32_t hold_point;     /* enum cpu_par_hold */
static bool hold_reached;

/* Tests stop the owner here until it is killed or let go. With IRQs masked a
 * kill takes effect after the section, so go on once it is marked. */
static void hold_at(uint32_t point)
{
    while (__atomic_load_n(&hold_point, __ATOMIC_ACQUIRE) == point) {
        __atomic_store_n(&hold_reached, true, __ATOMIC_RELEASE);
        if (!arch_irqs_enabled() &&
            __atomic_load_n(&task_current()->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
            return;
        }
        relax();
    }
}
#define HOLD_AT(point)  hold_at(point)
#define SPAWN_REFUSED() (__atomic_load_n(&hold_point, __ATOMIC_ACQUIRE) == CPU_PAR_REFUSE_SPAWN)
#else
#define HOLD_AT(point)  ((void)0)
#define SPAWN_REFUSED() false
#endif

/* ---- Tasks ---- */

/* Slot number + 1, or 0. Does not read the slot. */
static uint32_t slot_of(const struct task *t)
{
    const struct task *base = task_slot(0);
    if (t == NULL || base == NULL || t < base || t >= base + MAX_TASKS) {
        return 0;
    }
    return (uint32_t)(t - base + 1);
}

static par_id_t id_of(const struct task *t)
{
    const uint32_t slot = slot_of(t);
    return slot == 0 ? 0 : ((uint64_t)t->generation << 32) | slot;
}

static struct task *task_of(par_id_t id)
{
    return task_slot((uint32_t)id - 1u);
}

static uint32_t generation_of(par_id_t id)
{
    return (uint32_t)(id >> 32);
}

static inline bool task_state_has_ended(task_state_t st)
{
    return st == TASK_TERMINATED || st == TASK_DESTROYED;
}

/* Whether the task can never execute another instruction. True is proof, see
 * the top of the file; false says nothing. */
static bool task_never_runs(par_id_t id)
{
    if (id == 0) {
        return true;
    }
    if (task_is_over(task_of(id), generation_of(id))) {
        return true;
    }
    /* Its CPU stopped a moment ago, or for good, and nobody ended it. */
    if (__atomic_load_n(&lost_cpus, __ATOMIC_ACQUIRE) != 0) {
        for (uint32_t c = 0; c < MAX_CPUS; c++) {
            if (__atomic_load_n(&lost_task[c], __ATOMIC_ACQUIRE) == id) {
                return true;
            }
            /* No generation was recorded, and none is needed: the slot is
             * not reused while this names it. schedule() sets on_cpu before
             * it makes a task current. Only the CPU's next switch clears it,
             * which never comes, or sched_settle_dead_cpu(), and
             * cpu_par_cpu_settling() comes before that. Until then
             * task_destroy refuses the slot. (assigned_cpu proves nothing
             * here: a wake can queue the task elsewhere before its CPU has
             * switched out.) */
            if (__atomic_load_n(&lost_slot[c], __ATOMIC_ACQUIRE) == (uint32_t)id) {
                return true;
            }
        }
    }
    return false;
}

static inline bool cpu_is_lost(uint32_t cpu)
{
    return (__atomic_load_n(&lost_cpus, __ATOMIC_ACQUIRE) >> cpu) & 1u;
}

/* task_never_runs() for the worker of `cpu`, with the proof that only holds
 * for workers. */
static bool worker_never_runs(uint32_t cpu)
{
    const par_id_t id = STAT_GET(workers[cpu].id);
    if (task_never_runs(id)) {
        return true;
    }
    return cpu_is_lost(cpu) &&
           task_state_has_ended(__atomic_load_n(&task_of(id)->state, __ATOMIC_ACQUIRE));
}

void cpu_par_cpu_lost(void)
{
    const uint32_t cpu = cpu_id();
#if defined(FAULT_DUMP_SELFTEST)
    fault_dump_selftest_slot_read(cpu);
#endif
    __atomic_store_n(&lost_task[cpu], id_of(task_current()), __ATOMIC_RELEASE);
    __atomic_fetch_or(&lost_cpus, 1u << cpu, __ATOMIC_ACQ_REL);
}

void cpu_par_cpu_lost_unread(void)
{
    const uint32_t cpu = cpu_id();
    __atomic_store_n(&lost_slot[cpu], slot_of(task_current_on_cpu(cpu)), __ATOMIC_RELEASE);
    __atomic_fetch_or(&lost_cpus, 1u << cpu, __ATOMIC_ACQ_REL);
}

void cpu_par_cpu_back(uint32_t cpu)
{
    __atomic_fetch_and(&lost_cpus, ~(1u << cpu), __ATOMIC_ACQ_REL);
    __atomic_store_n(&lost_task[cpu], 0u, __ATOMIC_RELEASE);
}

void cpu_par_cpu_settling(uint32_t cpu)
{
    /* lost_slot has no generation, so it must be gone before the slot can be
     * reused. Until the task is ended an owner just waits. A CPU that halted
     * inside its dump is not off and gets here only if PSCI wrongly says that
     * it is. The stores that let go of the slot are releases, so whoever sees
     * a new task there sees this too. */
    __atomic_store_n(&lost_slot[cpu], 0u, __ATOMIC_RELEASE);
}

/* ---- A lane's part of the loop ---- */

static uint32_t run_chunks(uint32_t lane)
{
    uint32_t done = 0;
    while (__atomic_load_n(&job.failed, __ATOMIC_RELAXED) == 0) {
        /* Cannot wrap: every lane stops at its first value >= chunks. */
        const uint32_t c = __atomic_fetch_add(&job.next, 1u, __ATOMIC_RELAXED);
        if (c >= job.chunks) {
            break;
        }
        if (lane != 0) {
            HOLD_AT(CPU_PAR_HOLD_WORKER);
        }
        const uint64_t begin = (uint64_t)c * job.chunk;
        const uint64_t end = begin + job.chunk;
        if (!job.fn(job.ctx, (uint32_t)begin, end < job.n ? (uint32_t)end : job.n, lane)) {
            __atomic_store_n(&job.failed, 1u, __ATOMIC_RELAXED);
            break;
        }
        done++;
    }
    return done;
}

/* ---- Workers ---- */

/* Return when `w->state` is no longer `seen`, or after a short while. */
static void wait_for_change(const struct par_worker *w, uint32_t seen)
{
#if defined(SMP_NOTIFY_SGI)
    if (__atomic_load_n(&wait_mode, __ATOMIC_RELAXED) == CPU_PAR_WAIT_WFE) {
        /* The exclusive load arms this CPU's monitor on the state word; the
         * owner's store to it clears the monitor, which ends the WFE. If the
         * store came first the load sees it. The CPU's tick bounds the wait
         * (SMP_NOTIFY_SGI: every CPU of this build has one). */
        uint32_t v;
        __asm__ volatile("ldaxr %w0, %1" : "=r"(v) : "Q"(w->state) : "memory");
        if (v == seen) {
            __asm__ volatile("wfe" ::: "memory");
        }
        return;
    }
#endif
    for (uint32_t i = 0; i < 32u; i++) {
        if (__atomic_load_n(&w->state, __ATOMIC_RELAXED) != seen) {
            return;
        }
        relax();
    }
}

static void worker_sleep(struct par_worker *w)
{
    /* The poster stores POSTED and then reads `asleep`; this stores `asleep`
     * and then reads the state. One of the two sees the other. A wake that
     * comes before the sleep ends it at once (TASK_FLAG_WAKEUP_PENDING). */
    __atomic_store_n(&w->asleep, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&w->state, __ATOMIC_SEQ_CST) != PAR_POSTED) {
        task_sleep_ms(PAR_SLEEP_MS);
    }
    __atomic_store_n(&w->asleep, 0u, __ATOMIC_SEQ_CST);
}

static void worker_entry(void *arg)
{
    struct par_worker *w = arg;
    const uint32_t cpu = (uint32_t)(w - workers);
    uint32_t idle_seen = sched_diag[cpu].idle_loops;
    uint64_t idle_at = timer_get_count();   /* when idle_seen last changed */
    uint64_t waiting = idle_at;             /* since when there is nothing to do */
    uint64_t counted = idle_at;             /* wait_ticks has the time up to here */
    uint64_t yielded = idle_at;

    for (;;) {
        const uint32_t st = __atomic_load_n(&w->state, __ATOMIC_ACQUIRE);
        uint64_t now = timer_get_count();

        const uint32_t idle_now = sched_diag[cpu].idle_loops;
        if (idle_now != idle_seen) {
            idle_seen = idle_now;
            idle_at = now;
        } else if (now - idle_at > us_to_ticks(PAR_NAP_MS * 1000u)) {
            /* Whatever is posted: the owner does without this lane. The
             * back-off sleep also sleeps with a wake pending, and keeps it. */
            STAT_ADD(w->naps, 1u);
            task_backoff_sleep_ms(1u);
            idle_at = waiting = counted = yielded = timer_get_count();
            continue;
        }

        if (st == PAR_POSTED) {
            STAT_ADD(w->wait_ticks, now - counted);
            if (!kill_defer_enter()) {
                return;         /* a kill is pending and ends this task */
            }
            uint32_t posted = PAR_POSTED;
            if (__atomic_compare_exchange_n(&w->state, &posted, PAR_RUNNING, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                const uint32_t done = run_chunks(w->lane);
                STAT_ADD(w->chunks, done);
                STAT_ADD(w->run_ticks, timer_get_count() - now);
                __atomic_store_n(&w->state, PAR_IDLE, __ATOMIC_RELEASE);
            }
            kill_defer_exit();  /* does not return if a kill came meanwhile */
            waiting = counted = timer_get_count();
            continue;
        }

        STAT_ADD(w->wait_ticks, now - counted);
        counted = now;
        if (st == PAR_PARKED || now - waiting > us_to_ticks(PAR_AWAKE_US)) {
            worker_sleep(w);
            waiting = counted = yielded = timer_get_count();
            continue;
        }
        if (now - yielded > us_to_ticks(PAR_YIELD_US)) {
            yield();
            yielded = timer_get_count();
            continue;
        }
        wait_for_change(w, st);
    }
}

/* Owner only. Leaves w->id 0 if the task can't be created. */
static void spawn_worker(uint32_t cpu)
{
    static const char *const names[] = {
        "cpu_par/0", "cpu_par/1", "cpu_par/2", "cpu_par/3",
        "cpu_par/4", "cpu_par/5", "cpu_par/6", "cpu_par/7",
    };
    _Static_assert(sizeof(names) / sizeof(names[0]) == MAX_CPUS, "one name per CPU");
    struct par_worker *w = &workers[cpu];
    w->id = 0;
    w->kill_tried = 0;
    __atomic_store_n(&w->state, PAR_IDLE, __ATOMIC_RELAXED);
    __atomic_store_n(&w->asleep, 0u, __ATOMIC_RELAXED);
    /* IRQs masked: a kill of this task from another CPU then takes effect
     * after the worker is known and queued. In between it would cost a task
     * slot, or this CPU's lane, until a reboot. */
    const irq_flags_t flags = irq_save();
    /* Higher, a worker would hold off the ordinary tasks of its CPU; lower,
     * any of them would stop a step. The shells, net_pump and the CPU
     * supervisor are lower, but run on CPU 0, which has no worker. */
    struct task *t = SPAWN_REFUSED() ? NULL :
        task_create_with_priority(names[cpu], worker_entry, w, TASK_PRIORITY_NORMAL);
    if (t != NULL) {
        task_set_affinity(t, cpu);
        w->id = id_of(t);       /* before the add: the task may run at once */
        HOLD_AT(CPU_PAR_HOLD_SPAWN);
        if (scheduler_add_task(t) != 0) {
            /* The CPU stopped after this step chose it (#1692). */
            w->id = 0;
            scheduler_terminate_task(t);
            task_destroy(t);
            t = NULL;
        }
    }
    irq_restore(flags);
    if (t == NULL) {
        STAT_ADD(stats.spawn_failures, 1u);
        spawn_failed_at = timer_get_count();
        if (!spawn_failing) {
            spawn_failing = true;
            WARN("cpu_par: cannot create the worker of CPU %u; loops run on fewer CPUs", cpu);
        }
        return;
    }
    spawn_failing = false;
    STAT_ADD(stats.spawned, 1u);
}

/* ---- The owner's side ---- */

#define PAR_NO_LIMIT    UINT64_MAX

/* Take the loop back from the worker of `cpu`, or wait until it is done with
 * it. Returns false if the worker was lost in the loop, or if it is still
 * RUNNING after `limit` ticks. */
static bool join_worker(uint32_t cpu, uint64_t limit)
{
    struct par_worker *w = &workers[cpu];
    uint32_t posted = PAR_POSTED;
    if (__atomic_compare_exchange_n(&w->state, &posted, PAR_IDLE, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        STAT_ADD(stats.revoked, 1u);
        return true;
    }
    if (posted != PAR_RUNNING) {
        return true;
    }
    const uint64_t start = timer_get_count();
    bool finished = true;
    while (__atomic_load_n(&w->state, __ATOMIC_ACQUIRE) == PAR_RUNNING) {
        const uint64_t now = timer_get_count();
        if (now - start < us_to_ticks(PAR_JOIN_SPIN_US)) {
            relax();
            continue;
        }
        /* Read first: a CPU seen as lost has its last task recorded. */
        const bool lost = cpu_is_lost(cpu);
        if (worker_never_runs(cpu)) {
            /* It may have finished just before it ended. */
            finished = __atomic_load_n(&w->state, __ATOMIC_ACQUIRE) != PAR_RUNNING;
            w->id = 0;
            __atomic_store_n(&w->state, PAR_IDLE, __ATOMIC_RELEASE);
            break;
        }
        if (lost && (w->kill_tried == 0 ||
                     (limit != 0 &&
                      now - w->kill_tried > us_to_ticks(PAR_KILL_RETRY_MS * 1000u)))) {
            /* Not the task the fault stopped, so it waits on the queue of a
             * CPU that no longer runs it. Take it off; the next look at
             * worker_never_runs() then has its proof, or does not. A kill
             * that fails takes a second, so a caller that only looks
             * (limit 0, once per token) does not repeat it. */
            w->kill_tried = now;
            (void)task_kill(task_of(w->id), generation_of(w->id));
            continue;
        }
        if (now - start > limit) {
            finished = false;
            break;
        }
        if (now - start < us_to_ticks(PAR_JOIN_YIELD_US)) {
            yield();
        } else {
            /* It has lost its CPU, perhaps to this task. */
            task_backoff_sleep_ms(1u);
        }
    }
    STAT_ADD(stats.join_ticks, timer_get_count() - start);
    return finished;
}

static bool cpu_is_usable(uint32_t cpu, uint32_t self)
{
    return cpu != self && cpu_is_online(cpu) && !cpu_is_lost(cpu) &&
           !sched_is_core_isolated(cpu);
}

uint32_t cpu_par_max_lanes(void)
{
    const uint32_t self = cpu_id();
    uint32_t lanes = 1;
    for (uint32_t c = 1; c < cpu_count && c < MAX_CPUS; c++) {
        lanes += cpu_is_usable(c, self) ? 1u : 0u;
    }
    return lanes;
}

static bool pool_is_mine(void)
{
    const par_id_t owner = __atomic_load_n(&pool_owner, __ATOMIC_ACQUIRE);
    return owner != 0 && owner == id_of(task_current());
}

uint32_t cpu_par_lanes(void)
{
    return pool_is_mine() ? step.lanes : 1u;
}

static bool owner_is_gone(par_id_t owner)
{
    return owner != 0 && task_never_runs(owner & ~(par_id_t)PAR_TAKEOVER);
}

/* Claim the pool of the dead owner `gone` for `me` once no worker is in that
 * owner's loop, whose result is nobody's. On success pool_owner is `me` with
 * PAR_TAKEOVER, for the caller to replace. False, with the pool as before, if
 * another task was faster or a worker is still RUNNING after `limit` ticks. */
static bool take_over(par_id_t gone, par_id_t me, uint64_t limit)
{
    par_id_t owner = gone;
    if (!__atomic_compare_exchange_n(&pool_owner, &owner, me | PAR_TAKEOVER, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return false;
    }
    __atomic_store_n(&job.failed, 1u, __ATOMIC_RELAXED);    /* no more chunks */
    const uint64_t start = timer_get_count();
    for (uint32_t c = 1; c < MAX_CPUS; c++) {
        const uint64_t waited = timer_get_count() - start;
        (void)join_worker(c, waited < limit ? limit - waited : 0u);
        if (__atomic_load_n(&workers[c].state, __ATOMIC_ACQUIRE) == PAR_RUNNING) {
            __atomic_store_n(&pool_owner, gone, __ATOMIC_RELEASE);
            return false;
        }
    }
    STAT_ADD(stats.reclaimed, 1u);
    return true;
}

/* Every worker, not only this step's: a pool taken over from a dead owner can
 * have more of them IDLE. */
static void park_and_release(void)
{
    for (uint32_t c = 1; c < MAX_CPUS; c++) {
        uint32_t idle = PAR_IDLE;
        (void)__atomic_compare_exchange_n(&workers[c].state, &idle, PAR_PARKED, false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    HOLD_AT(CPU_PAR_HOLD_END);
    __atomic_store_n(&pool_owner, 0u, __ATOMIC_RELEASE);
}

bool cpu_par_stop_dead_loop(uint32_t wait_ms)
{
    const par_id_t me = id_of(task_current());
    const uint64_t limit = arch_irqs_enabled() ? us_to_ticks((uint64_t)wait_ms * 1000u) : 0u;
    const uint64_t start = timer_get_count();
    for (;;) {
        const par_id_t owner = __atomic_load_n(&pool_owner, __ATOMIC_ACQUIRE);
        const uint64_t waited = timer_get_count() - start;
        if (owner_is_gone(owner)) {
            if (me != 0 && take_over(owner, me, waited < limit ? limit - waited : 0u)) {
                park_and_release();
                return true;
            }
        } else if ((owner & PAR_TAKEOVER) == 0) {
            return true;        /* free, or a live owner's own loops */
        }
        if (me == 0 || timer_get_count() - start >= limit) {
            return false;
        }
        task_backoff_sleep_ms(1u);
    }
}

uint32_t cpu_par_begin(uint32_t want)
{
    const par_id_t me = id_of(task_current());
    if (me == 0) {
        return 1;
    }
    par_id_t owner = __atomic_load_n(&pool_owner, __ATOMIC_ACQUIRE);
    if (owner == me) {
        step.depth++;
        return step.lanes;
    }
    if (want < 2u || !arch_irqs_enabled()) {
        return 1;
    }
    const uint32_t self = cpu_id();
    uint32_t cpus[MAX_CPUS] = {0};      /* by lane; [0], the owner, is not used */
    uint32_t lanes = 1;
    for (uint32_t c = 1; c < cpu_count && c < MAX_CPUS && lanes < want; c++) {
        if (cpu_is_usable(c, self)) {
            cpus[lanes++] = c;
        }
    }
    if (lanes < 2u) {
        return 1;
    }
    bool mine;
    if (owner == 0) {
        mine = __atomic_compare_exchange_n(&pool_owner, &owner, me, false,
                                           __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    } else {
        /* Bounded: a worker may never finish, and this task holds the locks
         * of a prompt. Without the pool the step runs on this CPU alone. The
         * next steps only look whether that worker is done by now. */
        const par_id_t gone = owner;
        const bool looked = __atomic_load_n(&stuck_owner, __ATOMIC_RELAXED) == gone;
        mine = owner_is_gone(gone) &&
               take_over(gone, me, looked ? 0u : us_to_ticks(PAR_TAKEOVER_MS * 1000u));
        if (mine) {
            __atomic_store_n(&pool_owner, me, __ATOMIC_RELEASE);
        } else if (!looked && __atomic_load_n(&pool_owner, __ATOMIC_ACQUIRE) == gone &&
                   owner_is_gone(gone)) {
            __atomic_store_n(&stuck_owner, gone, __ATOMIC_RELAXED);
            WARN("cpu_par: a worker does not finish the loop of an ended task; "
                 "loops run on one CPU until it does");
        }
    }
    if (!mine) {
        STAT_ADD(stats.busy, 1u);
        return 1;
    }
    HOLD_AT(CPU_PAR_HOLD_BEGIN);
    step.depth = 1;
    step.lanes = lanes;
    memcpy(step.cpu, cpus, sizeof(cpus));
    step.ready = false;
    step.in_loop = false;
    step.begun = timer_get_count();
    STAT_ADD(stats.steps, 1u);
    return lanes;
}

void cpu_par_end(void)
{
    if (!pool_is_mine() || --step.depth != 0) {
        return;
    }
    STAT_ADD(stats.step_ticks, timer_get_count() - step.begun);
    park_and_release();
}

/* Post the job to at most `max` workers; returns the CPUs as a mask. */
static uint32_t post(uint32_t max)
{
    if (!step.ready) {
        step.ready = true;
        for (uint32_t lane = 1; lane < step.lanes; lane++) {
            const uint32_t cpu = step.cpu[lane];
            if (task_never_runs(workers[cpu].id) && !cpu_is_lost(cpu)) {
                workers[cpu].id = 0;
                if (!spawn_failing || timer_get_count() - spawn_failed_at >
                                          us_to_ticks(PAR_SPAWN_RETRY_MS * 1000u)) {
                    spawn_worker(cpu);
                }
            }
        }
    }
    /* The owner may have moved since the last loop; its CPU's worker could
     * only take turns with it. */
    const uint32_t self = cpu_id();
    uint32_t mask = 0;
    for (uint32_t lane = 1; lane < step.lanes && max != 0; lane++) {
        const uint32_t cpu = step.cpu[lane];
        struct par_worker *w = &workers[cpu];
        if (cpu == self || w->id == 0 || cpu_is_lost(cpu)) {
            continue;
        }
        w->lane = lane;
        __atomic_store_n(&w->state, PAR_POSTED, __ATOMIC_SEQ_CST);
        mask |= 1u << cpu;
        max--;
    }
    for (uint32_t cpu = 1; cpu < MAX_CPUS; cpu++) {
        struct par_worker *w = &workers[cpu];
        if (!((mask >> cpu) & 1u) || __atomic_load_n(&w->asleep, __ATOMIC_SEQ_CST) == 0) {
            continue;
        }
        /* Whoever takes `asleep` owes the wake. With interrupts on, an owner
         * killed in between never sends it, and as `asleep` is 0 no later one
         * does: the worker is missing until PAR_SLEEP_MS is over (#1772). */
        const irq_flags_t flags = irq_save();
        if (__atomic_exchange_n(&w->asleep, 0u, __ATOMIC_SEQ_CST) != 0 &&
            !task_never_runs(w->id)) {
            RACE_INJECT_POINT(RI_S3_PAR_WAKE);
            STAT_ADD(stats.wakes, 1u);
            /* Killed since the check, with its slot in use again: the new
             * task gets one early wake, which sleepers must stand anyway. */
            task_sleep_wake(task_of(w->id));
        }
        irq_restore(flags);
    }
    return mask;
}

bool cpu_par_for(cpu_par_fn fn, const void *ctx, size_t ctx_size, uint32_t n, uint32_t chunk)
{
    if (n == 0) {
        return true;
    }
    if (chunk == 0) {
        chunk = 1;
    }
    const uint32_t chunks = (uint32_t)(((uint64_t)n + chunk - 1u) / chunk);
    /* The room above `chunks` is for the lanes' last fetches in run_chunks. */
    if (chunks < 2u || chunks > UINT32_MAX - MAX_CPUS || ctx_size > CPU_PAR_CTX_MAX ||
        !pool_is_mine() || step.in_loop || !arch_irqs_enabled()) {
        return fn(ctx, 0, n, 0);
    }

    step.in_loop = true;
    memcpy(job.ctx, ctx, ctx_size);
    job.fn = fn;
    job.n = n;
    job.chunk = chunk;
    job.chunks = chunks;
    __atomic_store_n(&job.failed, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&job.next, 0u, __ATOMIC_RELAXED);
    const uint32_t mask = post(chunks - 1u);

    STAT_ADD(stats.chunks, run_chunks(0));

    bool lost = false;
    for (uint32_t cpu = 1; cpu < MAX_CPUS; cpu++) {
        if (((mask >> cpu) & 1u) && !join_worker(cpu, PAR_NO_LIMIT)) {
            lost = true;
        }
    }
    bool ok = __atomic_load_n(&job.failed, __ATOMIC_RELAXED) == 0;
    if (mask != 0) {
        STAT_ADD(stats.loops, 1u);
    }
    if (lost) {
        STAT_ADD(stats.lost, 1u);
        WARN("cpu_par: a worker ended in a loop; the loop is done again on one CPU");
        ok = fn(job.ctx, 0, n, 0);
    }
    step.in_loop = false;
    return ok;
}

/* ---- Statistics ---- */

bool cpu_par_set_wait(enum cpu_par_wait mode)
{
#if !defined(SMP_NOTIFY_SGI)
    if (mode == CPU_PAR_WAIT_WFE) {
        return false;
    }
#endif
    __atomic_store_n(&wait_mode, (uint32_t)mode, __ATOMIC_RELAXED);
    return true;
}

void cpu_par_get_stats(struct cpu_par_stats *out)
{
    memset(out, 0, sizeof(*out));
    out->steps = STAT_GET(stats.steps);
    out->busy = STAT_GET(stats.busy);
    out->loops = STAT_GET(stats.loops);
    out->revoked = STAT_GET(stats.revoked);
    out->lost = STAT_GET(stats.lost);
    out->spawned = STAT_GET(stats.spawned);
    out->spawn_failures = STAT_GET(stats.spawn_failures);
    out->reclaimed = STAT_GET(stats.reclaimed);
    out->wakes = STAT_GET(stats.wakes);
    out->wait_mode = STAT_GET(wait_mode);
    out->lost_cpus = STAT_GET(lost_cpus);
    out->step_ns = ticks_to_ns(STAT_GET(stats.step_ticks));
    out->join_ns = ticks_to_ns(STAT_GET(stats.join_ticks));
    out->chunks[0] = STAT_GET(stats.chunks);
    for (uint32_t c = 1; c < MAX_CPUS; c++) {
        const struct par_worker *w = &workers[c];
        if (!worker_never_runs(c)) {
            out->workers++;
            out->asleep += STAT_GET(w->asleep) != 0 ? 1u : 0u;
        }
        out->naps += STAT_GET(w->naps);
        out->chunks[c] = STAT_GET(w->chunks);
        out->run_ns[c] = ticks_to_ns(STAT_GET(w->run_ticks));
        out->wait_ns[c] = ticks_to_ns(STAT_GET(w->wait_ticks));
    }
}

void cpu_par_reset_stats(void)
{
    STAT_ZERO(stats.steps);
    STAT_ZERO(stats.busy);
    STAT_ZERO(stats.loops);
    STAT_ZERO(stats.revoked);
    STAT_ZERO(stats.lost);
    STAT_ZERO(stats.spawned);
    STAT_ZERO(stats.spawn_failures);
    STAT_ZERO(stats.reclaimed);
    STAT_ZERO(stats.wakes);
    STAT_ZERO(stats.chunks);
    STAT_ZERO(stats.step_ticks);
    STAT_ZERO(stats.join_ticks);
    for (uint32_t c = 1; c < MAX_CPUS; c++) {
        STAT_ZERO(workers[c].naps);
        STAT_ZERO(workers[c].chunks);
        STAT_ZERO(workers[c].run_ticks);
        STAT_ZERO(workers[c].wait_ticks);
    }
}

/* ---- Tests ---- */

#if defined(ENABLE_BOOT_TESTS)
struct task *cpu_par_worker_for_test(uint32_t cpu)
{
    const par_id_t id = STAT_GET(workers[cpu].id);
    return id != 0 && !worker_never_runs(cpu) ? task_of(id) : NULL;
}

void cpu_par_hold_for_test(enum cpu_par_hold point)
{
    __atomic_store_n(&hold_reached, false, __ATOMIC_RELEASE);
    __atomic_store_n(&hold_point, (uint32_t)point, __ATOMIC_RELEASE);
}

bool cpu_par_held_for_test(void)
{
    return __atomic_load_n(&hold_reached, __ATOMIC_ACQUIRE);
}

bool cpu_par_asleep_for_test(uint32_t cpu)
{
    return __atomic_load_n(&workers[cpu].asleep, __ATOMIC_ACQUIRE) != 0;
}

bool cpu_par_never_runs_for_test(const struct task *t)
{
    return task_never_runs(id_of(t));
}

size_t cpu_par_percpu_layout(const struct percpu_layout_ent **tab)
{
    static const struct percpu_layout_ent ents[] = {
        PERCPU_LAYOUT_ENT(workers),
    };
    *tab = ents;
    return sizeof(ents) / sizeof(ents[0]);
}
#endif
