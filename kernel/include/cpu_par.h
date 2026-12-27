/*
 * cpu_par.h — split a loop over the CPUs (#1170).
 *
 * The SLM forward pass runs its matrix rows and attention heads on several
 * CPUs. A task claims the pool for one decode step, runs any number of loops
 * and releases it:
 *
 *     uint32_t lanes = cpu_par_begin(4);      // 1: no help, still valid
 *     cpu_par_for(fn, &ctx, sizeof(ctx), n, chunk);
 *     cpu_par_end();
 *
 * The caller is lane 0 and works too. Lanes 1.. are worker tasks, one pinned
 * to each secondary CPU, created when a loop first needs them. Without a
 * claimed pool cpu_par_for() is a plain call of `fn` over the whole range, so
 * code that uses it needs no second path.
 *
 * See kernel/src/cpu_par.c for the design and what happens when a worker or
 * the caller is killed, and docs/scheduler.md for the overview.
 */

#ifndef CPU_PAR_H
#define CPU_PAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config.h"

/* Bytes of context cpu_par_for() copies, 16-byte aligned. */
#define CPU_PAR_CTX_MAX     128u

/*
 * Do items [begin, end). `lane` is below cpu_par_begin()'s result and no two
 * running calls have the same one, so it can index scratch memory. Returns
 * false to fail the loop.
 *
 * The contract, which the recovery from a lost worker rests on:
 *   - It writes the same bytes for an item whoever runs it and however often:
 *     after a worker is lost, every item is done again. So no output may
 *     overlap an input, and an output is stored, never added to.
 *   - Whatever else it writes is on its own stack or in scratch memory of its
 *     lane.
 *   - It does not sleep, yield, take a lock, call cpu_par_*, or keep `ctx`.
 *   - What `ctx` points to is not on the caller's stack: a caller that is
 *     terminated in mid-loop loses its stack at once, while workers finish
 *     their chunks.
 */
typedef bool (*cpu_par_fn)(const void *ctx, uint32_t begin, uint32_t end, uint32_t lane);

/*
 * Claim the pool for up to `want` lanes, the caller included. Returns the
 * lanes granted: 1 when there is no helper (one CPU, IRQs masked, pool taken
 * by another task). Pair every call with cpu_par_end(), whatever it returned.
 * Calls nest; an inner one gets the outer one's lanes. Wakes nobody: the
 * first loop does. Task context.
 */
uint32_t cpu_par_begin(uint32_t want);
void cpu_par_end(void);

/* The lanes the calling task holds; 1 if it holds none. */
uint32_t cpu_par_lanes(void);

/* The most lanes a cpu_par_begin() on this CPU could get now: the caller's
 * own, and every other secondary CPU that is online, not isolated and has not
 * faulted. */
uint32_t cpu_par_max_lanes(void);

/*
 * Run `fn` over [0, n) in pieces of `chunk` items (the last may be shorter)
 * on the lanes the caller holds. Returns when every item is done and no
 * worker uses `fn` or its memory any more. False if a call of `fn` failed;
 * some items may then be undone. Task context; may create the workers, and
 * may sleep while a worker that has lost its CPU to other tasks finishes.
 */
bool cpu_par_for(cpu_par_fn fn, const void *ctx, size_t ctx_size, uint32_t n, uint32_t chunk);

/*
 * Call before freeing memory that loops of other tasks read, once no live
 * task can start a loop on it any more. If the pool's owner was terminated in
 * mid-step, stops its loop after the chunks in progress, waits until no
 * worker is in one, and frees the pool. True: no worker of a dead owner is
 * left, and the memory may go. False: one still runs after `wait_ms`, so the
 * memory must be kept. A live owner is not waited for. Task context; sleeps.
 */
bool cpu_par_stop_dead_loop(uint32_t wait_ms);

/* This CPU stops: the task it runs never continues, and the CPU is out of the
 * pool. Called on that CPU, IRQs masked, when no path back to the task is
 * left, by fault_dump_end(), which every fatal exception and panic() ends
 * with. */
void cpu_par_cpu_lost(void);
/* The same for a CPU that faulted inside its dump (fault_dump_nested_halt,
 * #1866): reads no task slot, because reading one may be what faulted. */
void cpu_par_cpu_lost_unread(void);
/* The task `cpu` was running is about to be ended, after which its slot may be
 * reused (sched_settle_dead_cpu, sched.h). Called right before that. */
void cpu_par_cpu_settling(uint32_t cpu);
/* `cpu` was restarted: it may have a worker again. Only after the task it was
 * running was ended (sched_settle_dead_cpu, sched.h). */
void cpu_par_cpu_back(uint32_t cpu);

/* How a worker waits for the next loop of a step. */
enum cpu_par_wait {
    CPU_PAR_WAIT_SPIN = 0,      /* poll with the CPU's spin hint */
    CPU_PAR_WAIT_WFE = 1,       /* sleep in WFE until the post */
};
/* Choose it, for measuring the two (#1170). Returns false if this build has
 * only the other one: WFE needs a tick on every CPU. */
bool cpu_par_set_wait(enum cpu_par_wait mode);

struct cpu_par_stats {
    uint32_t steps;             /* begins that got more than one lane */
    uint32_t busy;              /* begins refused: another task had the pool */
    uint32_t loops;             /* loops posted to at least one worker */
    uint32_t revoked;           /* posts no worker had started by the join */
    uint32_t lost;              /* workers lost in a loop, which was redone */
    uint32_t spawned;           /* worker tasks created */
    uint32_t spawn_failures;
    uint32_t reclaimed;         /* pools taken back from a dead caller */
    uint32_t wakes;             /* sleeping workers woken by a post */
    uint32_t naps;              /* forced sleeps, see cpu_par.c */
    uint32_t wait_mode;         /* enum cpu_par_wait */
    uint32_t workers;           /* worker tasks alive */
    uint32_t asleep;            /* of those, asleep */
    uint32_t lost_cpus;         /* mask of CPUs stopped by a fault, not restarted */
    uint64_t step_ns;           /* begin to end, steps with more than one lane */
    uint64_t join_ns;           /* the caller waiting for workers in loops */
    uint64_t chunks[MAX_CPUS];  /* pieces done: [0] by callers, [cpu] by its worker */
    uint64_t run_ns[MAX_CPUS];  /* worker of `cpu`: in loops */
    uint64_t wait_ns[MAX_CPUS]; /* ... awake with nothing to do */
};
void cpu_par_get_stats(struct cpu_par_stats *out);
/* Start the counters and times from 0 again. */
void cpu_par_reset_stats(void);

#if defined(ENABLE_BOOT_TESTS)
#include "percpu_layout.h"
struct task;
/* The worker task of `cpu`, NULL if there is none alive. */
struct task *cpu_par_worker_for_test(uint32_t cpu);
/* Stop owners at a point in the pool's code; _NONE lets them go on. */
enum cpu_par_hold {
    CPU_PAR_HOLD_NONE = 0,
    CPU_PAR_HOLD_BEGIN,         /* cpu_par_begin(), pool just claimed */
    CPU_PAR_HOLD_SPAWN,         /* a worker is created, not yet queued */
    CPU_PAR_HOLD_END,           /* cpu_par_end(), pool not yet free */
    CPU_PAR_REFUSE_SPAWN,       /* no hold: creating a worker fails */
    CPU_PAR_HOLD_WORKER,        /* not owners: every worker, in a chunk */
};
void cpu_par_hold_for_test(enum cpu_par_hold point);
/* Whether an owner has stopped there since. */
bool cpu_par_held_for_test(void);
/* Whether that worker sleeps, or is about to. */
bool cpu_par_asleep_for_test(uint32_t cpu);
/* Whether an owner would stop waiting for this task. */
bool cpu_par_never_runs_for_test(const struct task *t);
size_t cpu_par_percpu_layout(const struct percpu_layout_ent **tab);
#endif

#endif /* CPU_PAR_H */
