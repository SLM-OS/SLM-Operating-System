/*
 * steal_deque.h - Bounded deque for per-CPU work-stealing run queues
 *
 * Issue #59, Phase A data structure + unit tests; wired into the
 * scheduler by Phase B.
 *
 * =================================================================
 * LOCKING CONTRACT — READ BEFORE CALLING
 * =================================================================
 *
 * Every public function in this header is **lockless internally**.
 * The caller MUST hold the external per-CPU lock
 * `steal_deque_lock[cpu]` (cacheable `spinlock_t` array in
 * `kernel/sched/sched.c`) across the call. An embedded spinlock was
 * once barrier-only on Jetson (#166); keeping the lock in a separate
 * cacheable array keeps the deque API lockless.
 *
 * The one exception is `steal_deque_init`: it is invoked during
 * `scheduler_init` before any CPU other than the boot CPU is online,
 * so it runs without races and does not need the external lock.
 *
 * Unit tests hold no lock and rely on single-thread execution.
 *
 * =================================================================
 * Semantics
 * =================================================================
 *
 *   - Owner CPU pushes and pops at the "bottom" end (LIFO — cache-warm).
 *   - Thief CPUs steal at the "top" end (FIFO — oldest task).
 *   - Capacity is fixed and must be a power of two (cheap modulo).
 *
 * The deque stores struct task pointers; a NULL return signals empty.
 */

#ifndef STEAL_DEQUE_H
#define STEAL_DEQUE_H

#include <stdint.h>
#include "cacheline.h"
#include "config.h"     /* MAX_TASKS */

struct task; /* forward declaration */

/*
 * Capacity (#1210, #101). Must be a power of two and >= MAX_TASKS.
 *
 * Why >= MAX_TASKS is the invariant the code needs: the owner never pops
 * its own deque (pick_next_task takes the run-queue head), so entries
 * leave only when a thief steals past them. An entry is therefore not a
 * live task: before #1210 a CPU whose tasks were woken 32 times with no
 * thief probing filled with entries for tasks it had already run, and
 * every later push failed (task unstealable). steal_deque_push now keeps
 * at most one entry per task pointer (a second push of a pointer already
 * present refreshes that entry's generation in place) and, when the
 * index range is full, compacts out the NULL slots that
 * steal_deque_remove left. The live entries are then distinct struct
 * task pointers, all slots of the static task_table[MAX_TASKS], so with
 * capacity >= MAX_TASKS a push can never fail. The 32 that stood here
 * before was below MAX_TASKS (64), contrary to this same comment.
 */
#define STEAL_DEQUE_CAPACITY 64

_Static_assert((STEAL_DEQUE_CAPACITY & (STEAL_DEQUE_CAPACITY - 1)) == 0,
               "STEAL_DEQUE_CAPACITY must be a power of two");
_Static_assert(STEAL_DEQUE_CAPACITY >= MAX_TASKS,
               "STEAL_DEQUE_CAPACITY must be >= MAX_TASKS (kernel/include/config.h): "
               "with one entry per task pointer, a push then never fails (#1210)");

typedef struct {
    struct task *buf[STEAL_DEQUE_CAPACITY];
    /* Parallel array of generation captures (#139). gen_buf[i] is the
     * value of buf[i]->generation at push time. Steal / pop return
     * this alongside the pointer so the validator in sched_try_steal
     * can detect an ABA — if the current task->generation no longer
     * matches, the slot points at a recycled logical task and must
     * be discarded even if the state / assigned_cpu / affinity checks
     * would otherwise pass. */
    uint32_t gen_buf[STEAL_DEQUE_CAPACITY];
    uint32_t bottom;      /* next free slot on owner side */
    uint32_t top;         /* next slot to steal on thief side */
} CACHE_LINE_ALIGNED steal_deque_t;   /* no line shared by two CPUs' deques (#1263) */
CACHE_LINE_ASSERT_PADDED(steal_deque_t);

/*
 * Initialize an empty deque.
 *
 * Unlike every other entry point in this file, this one does NOT
 * require `steal_deque_lock[cpu]` — it is called from
 * `scheduler_init` on the boot CPU before any secondary CPU (and
 * therefore any thief) is online. Callers introducing a new init
 * site that can race with steals must add their own serialization.
 */
void steal_deque_init(steal_deque_t *d);

/*
 * Owner-side push (at bottom). Returns 0 on success, -1 if full.
 * Caller must hold the external steal-deque lock for this deque.
 *
 * At most one entry per task pointer (#1210): if `t` already has an entry,
 * that entry's captured generation is refreshed to t->generation and no
 * slot is added (it keeps its place; a thief takes it no later than a new
 * entry would be taken). If the index range is full, NULL slots left by
 * steal_deque_remove are compacted out first. -1 therefore means
 * STEAL_DEQUE_CAPACITY distinct task pointers are queued, which cannot
 * happen in the kernel (capacity >= MAX_TASKS, asserted above).
 */
int steal_deque_push(steal_deque_t *d, struct task *t);

/*
 * Owner-side pop (from bottom, LIFO). Returns the task or NULL if empty.
 * Intended for the owning CPU's schedule() fast path.
 * Caller must hold the external steal-deque lock.
 *
 * If `out_gen` is non-NULL and the return is non-NULL, the captured
 * generation counter for the returned task is written there. Callers
 * who need ABA detection (sched_try_steal) pass a real pointer;
 * callers that only need the task pointer pass NULL.
 */
struct task *steal_deque_pop(steal_deque_t *d, uint32_t *out_gen);

/*
 * Thief-side steal (from top, FIFO). Returns the task or NULL if empty.
 * Callable from any CPU. Caller must hold the external steal-deque
 * lock. `out_gen` semantics as for steal_deque_pop.
 */
struct task *steal_deque_steal(steal_deque_t *d, uint32_t *out_gen);

/* Current count of tasks in the deque (racy without external lock). */
uint32_t steal_deque_size(const steal_deque_t *d);

/* True if the deque has no tasks (racy without external lock). */
int steal_deque_is_empty(const steal_deque_t *d);

/*
 * Best-effort remove of a specific task pointer from the deque. O(n)
 * scan from top to bottom; sets the matching slot to NULL if found.
 * Callers: `scheduler_terminate_task` and anywhere else a task pointer
 * is about to become stale (task_destroy, task_table recycle), to
 * prevent an ABA race where a thief steals a NULL-cleared slot and
 * a recycled task pointer reuses that slot before the thief validates.
 *
 * The steal path skips NULL slots during traversal, so a NULL'd slot
 * is effectively gone.
 *
 * Returns the number of slots cleared (0 or 1). Caller must hold the
 * external steal-deque lock.
 */
int steal_deque_remove(steal_deque_t *d, struct task *t);

#endif /* STEAL_DEQUE_H */
