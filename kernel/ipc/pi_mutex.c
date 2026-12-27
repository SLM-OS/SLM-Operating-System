/*
 * pi_mutex.c - Priority-Inheriting Mutex Implementation
 *
 * Implements priority inheritance to prevent unbounded priority inversion.
 */

#include "pi_mutex.h"
#include "task.h"
#include "sched.h"
#include "spinlock.h"
#include "lockdep.h"
#include "debug.h"
#include "smp.h"
#include "steal_race.h"
#include "race_points_s3.h"

/* Statistics */
static volatile uint32_t total_inversions = 0;
static volatile int last_inversion_flag = 0;

/* Serializes raises of task->pi_priority. A per-mutex guard isn't enough: two
 * waiters on two mutexes held by one task hold different guards, and a plain
 * check-then-set could lose the higher value. Not an atomic max, because
 * struct task is in NC memory on Pi 5 / Jetson, where exclusive operations
 * aren't safe; this lock lives in cacheable memory. The struct gives the lock a
 * whole cache line: the Pi 5 lock path cleans the line, and aligning the lock
 * alone would leave other variables in the rest of it. */
static struct {
    spinlock_t lock;
} __attribute__((aligned(64))) pi_floor = { SPINLOCK_INIT };

/*
 * Initialize a priority-inheriting mutex.
 */
void pi_mutex_init(pi_mutex_t *mutex)
{
    spin_init(&mutex->guard);
    mutex->owner = NULL;
    mutex->wait_head = NULL;
    mutex->wait_tail = NULL;
    mutex->locked = 0;
}

/*
 * The calling task takes a free mutex (fast path, guard held): count it in
 * self->pi_mutexes_held, unless the task has been killed. No lock is taken
 * (sched-1 S3 r3, struct task's wait_lock in task.h): the count is added
 * atomically (an unlock by another task may subtract from it), then
 * task_wait_quiesce() (full barrier, wait until wait_lock is free), then
 * TERMINATED is checked. task_kill takes wait_lock with a barrier and then
 * reads the count: either it sees the count and refuses (#1147, a mutex
 * owned by a reclaimed slot blocks every later locker), or this side sees
 * its lock word held, waits for its release and then sees the TERMINATED
 * it stored, takes the count back and returns false (the caller must not
 * take the mutex and must die).
 */
static bool note_mutex_acquired_self(struct task *self)
{
    __atomic_add_fetch(&self->pi_mutexes_held, 1, __ATOMIC_RELAXED);
    task_wait_quiesce(self);
    if (__atomic_load_n(&self->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
        __atomic_sub_fetch(&self->pi_mutexes_held, 1, __ATOMIC_RELAXED);
        return false;
    }
    return true;
}

/*
 * Hand-off (guard held): `task` was BLOCKED and linked in this mutex's wait
 * queue and has just been unlinked. Count the mutex for it and take it out
 * of the wait (BLOCKED -> READY, task_wake_locked). A kill can only change a
 * linked waiter under this guard (pi_mutex_kill_detach), so `task` is not
 * TERMINATED; the count is added before READY is published, so a kill that
 * reads READY also sees the count and refuses.
 */
static void note_mutex_handoff(struct task *task)
{
    __atomic_add_fetch(&task->pi_mutexes_held, 1, __ATOMIC_RELAXED);
    task_wake_locked(task);
}

/*
 * Raise `task`'s inherited priority to at least `priority`. Guard held.
 * Returns true if it changed.
 *
 * Stored apart from effective_priority, which every run-queue insertion
 * recomputes (#1103). It is set even when the task is currently at or above
 * `priority`: that level may only be temporary (an AI level, a deadline boost,
 * a priority someone lowers later), and the task must not fall below a waiter
 * when it ends.
 */
static bool raise_inherited_priority(struct task *task, uint8_t priority)
{
    bool raised = false;
    irq_flags_t flags = spin_lock_irqsave(&pi_floor.lock);

    if (priority > task->pi_priority) {
        task->pi_priority = priority;
        raised = true;
    }

    spin_unlock_irqrestore(&pi_floor.lock, flags);
    return raised;
}

/*
 * Make `caller`'s priority a floor for the owner, and boost the owner now if
 * caller outranks it. Must be called with guard held.
 *
 * Returns: true if the owner's floor or effective priority changed, so its
 * run-queue position needs refreshing. Also true when only the floor rose: a
 * re-queue in flight on another CPU may have read the old floor.
 */
static bool try_boost_owner(pi_mutex_t *mutex, struct task *caller)
{
    struct task *owner = mutex->owner;

    if (!owner || !caller) {
        return false;
    }

    bool changed = raise_inherited_priority(owner, caller->effective_priority);

    /* Check if caller has higher priority than owner's effective priority */
    if (caller->effective_priority > owner->effective_priority) {
        /* Priority inversion detected! Boost owner. Not a console line in
         * normal builds: the guard is held with interrupts off, and one line
         * takes about 7 ms at 115200 baud (#1594). */
        DEBUG_PRINT("PI: Boosting task '%s' (pri %u->%u) for waiter '%s' (pri %u)",
                    owner->name, owner->effective_priority, caller->effective_priority,
                    caller->name, caller->effective_priority);

        owner->effective_priority = caller->effective_priority;
        total_inversions++;
        last_inversion_flag = 1;
        changed = true;
    }

    return changed;
}

/*
 * Acquire a priority-inheriting mutex.
 *
 * If the mutex is held, the caller is appended to a FIFO wait queue
 * and marked TASK_BLOCKED. The scheduler removes it from the run
 * queue; pi_mutex_unlock wakes the highest-priority waiter. This
 * replaces the previous spin-wait loop (#93).
 */
void pi_mutex_lock(pi_mutex_t *mutex)
{
    struct task *self = task_current();

    last_inversion_flag = 0;

    irq_flags_t flags = spin_lock_irqsave(&mutex->guard);

    if (!mutex->locked) {
        /* Fast path: mutex is free. A task killed while running (#1147)
         * does not take it: it would die holding it. */
        if (!note_mutex_acquired_self(self)) {
            spin_unlock_irqrestore(&mutex->guard, flags);
            task_die_killed();
        }
        mutex->locked = 1;
        mutex->owner = self;
        spin_unlock_irqrestore(&mutex->guard, flags);
        return;
    }

    /* Mutex is held — boost owner and block. A holder waiting in a run queue
     * is still at its old position, so move it, or everything queued ahead of
     * that position runs first. This is the one place the guard nests around
     * an rq_lock (never the reverse: nothing under rq_lock takes a pi_mutex).
     * Holding the guard keeps the owner from releasing the mutex meanwhile, and
     * no hand-off can see this task until the guard is dropped below, so this
     * adds nothing to the time between it becoming visible and switching away. */
    if (try_boost_owner(mutex, self)) {
        sched_reposition_task(mutex->owner);
    }

    /* Enter the wait (#1147). A kill that marked this task TERMINATED while
     * it ran wins: it must not link itself (the next unlock would hand the
     * mutex to its reclaimed slot) nor overwrite TERMINATED with BLOCKED (the
     * kill would be lost). A floor it raised on the owner above stays until
     * the owner releases its last mutex: over-boosting is the safe side. */
    RACE_INJECT_POINT(RI_S3_PI_LOCK_BLOCK);
    if (!task_block_begin(self, TASK_WAIT_PI_MUTEX, mutex)) {
        spin_unlock_irqrestore(&mutex->guard, flags);
        task_die_killed();
    }

    /* Append to wait queue (FIFO). task->next is free because the
     * task is about to leave the run queue (TASK_BLOCKED removes it
     * from the scheduler's linked list). */
    self->next = NULL;
    if (mutex->wait_tail) {
        mutex->wait_tail->next = self;
    } else {
        mutex->wait_head = self;
    }
    mutex->wait_tail = self;

    spin_unlock_irqrestore(&mutex->guard, flags);

    /* Still running here, queued as a waiter: an unlock now makes this task
     * READY and puts it on a run queue and steal deque, so a thief can take
     * it before it has switched away (#1122). That is safe because no CPU
     * switches a task in while its on_cpu is set (pick_ready_locked, ADR
     * 0008); this point (empty unless RACE_INJECT=ON) widens the window
     * for test_pi_mutex_waiter_steal. */
    RACE_INJECT_POINT(RI_S2_PI_BLOCK_WINDOW);

    /* Deschedule — schedule() sees TASK_BLOCKED and won't pick us.
     * We resume here after pi_mutex_unlock wakes us and the scheduler
     * re-dispatches us. At that point the mutex is ours.
     *
     * A timer tick can fire between the state flip above and this call (IRQs
     * are enabled again). That is safe: schedule() re-queues only a
     * TASK_RUNNING task, so it just switches away from us without queueing
     * us, and we continue from here once woken. */
    LOCKDEP_MIGHT_SLEEP("pi_mutex_lock");
    schedule();
}

/*
 * Try to acquire without blocking.
 */
int pi_mutex_trylock(pi_mutex_t *mutex)
{
    struct task *self = task_current();

    irq_flags_t flags = spin_lock_irqsave(&mutex->guard);

    if (!mutex->locked && note_mutex_acquired_self(self)) {
        mutex->locked = 1;
        mutex->owner = self;

        spin_unlock_irqrestore(&mutex->guard, flags);
        return 1;
    }

    spin_unlock_irqrestore(&mutex->guard, flags);
    return 0;
}

bool pi_mutex_held_by_self(pi_mutex_t *mutex)
{
    struct task *self = task_current();
    irq_flags_t flags = spin_lock_irqsave(&mutex->guard);
    bool held = (mutex->locked && mutex->owner == self);
    spin_unlock_irqrestore(&mutex->guard, flags);
    return held;
}

/*
 * Release the mutex. The inherited priority is dropped only when this was
 * the last PI mutex the task held.
 *
 * If there are blocked waiters, the highest-priority one is woken
 * and directly given ownership of the mutex (hand-off) so it doesn't
 * need to re-acquire. This avoids a thundering-herd wake.
 *
 * A waiter pinned to a CPU that is off for good can never run (#1883). It is
 * passed over: the mutex goes on to the next one, and the waiter is ended.
 */
void pi_mutex_unlock(pi_mutex_t *mutex)
{
    struct task *refused = NULL;    /* handed the mutex in the last round */
    const irq_flags_t flags = irq_save();
again:
    spin_lock(&mutex->guard);

    struct task *owner = mutex->owner;

    if (owner) {
        /* Atomic, like every change of the count (#1147): the owner's own
         * fast path may add to it at the same time if another task
         * unlocks. A kill that reads the count just before this drop and
         * refuses is ordered before this unlock. */
        uint8_t held = __atomic_load_n(&owner->pi_mutexes_held, __ATOMIC_RELAXED);
        while (held > 0 &&
               !__atomic_compare_exchange_n(&owner->pi_mutexes_held, &held,
                                            (uint8_t)(held - 1u), false,
                                            __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        }
        /* Drop the inherited priority with the last mutex held: what an
         * earlier-released mutex contributed can't be told apart from what
         * one still held does, and over-boosting is the safe side. */
        if (owner->pi_mutexes_held == 0 && owner->pi_priority != 0) {
            uint8_t boosted = owner->effective_priority;
            owner->pi_priority = 0;
            sched_refresh_effective_priority(owner);
            if (owner->effective_priority != boosted) {
                DEBUG_PRINT("PI: Restoring task '%s' priority %u->%u",
                            owner->name, boosted, owner->effective_priority);
            }
        }
    }

    /* Pick the highest-priority waiter from the wait queue. Walk the
     * FIFO and select the one with the largest effective_priority;
     * unlink it. O(n) in waiter count, acceptable for the small queues
     * expected in SLM-OS. */
    struct task *best = NULL;
    struct task **best_prev_next = NULL;
    {
        struct task **pp = &mutex->wait_head;
        struct task *cur = mutex->wait_head;
        while (cur) {
            if (!best || cur->effective_priority > best->effective_priority) {
                best = cur;
                best_prev_next = pp;
            }
            pp = &cur->next;
            cur = cur->next;
        }
    }

    if (best) {
        /* Unlink `best` from the wait queue. */
        *best_prev_next = best->next;
        if (mutex->wait_tail == best) {
            /* Recalculate tail: walk from head (short list). */
            mutex->wait_tail = NULL;
            struct task *t = mutex->wait_head;
            while (t) {
                mutex->wait_tail = t;
                t = t->next;
            }
        }
        best->next = NULL;

        /* Hand off ownership directly — the woken task resumes inside
         * pi_mutex_lock after its schedule() call and finds the mutex
         * already acquired on its behalf. */
        mutex->owner = best;
        /* mutex->locked stays 1. `best` outranks or matches the waiters left
         * in the queue, but only for now: they set its floor. */
        for (struct task *t = mutex->wait_head; t; t = t->next) {
            raise_inherited_priority(best, t->effective_priority);
        }

        /* Counts the acquisition and sets READY (task_wake_locked). */
        note_mutex_handoff(best);

        /* Interrupts stay masked until `best` is queued (#1772): it owns the
         * mutex and is READY on no queue, and an unlocker killed and
         * preempted here would never queue it. */
        spin_unlock(&mutex->guard);

        /* Re-add the woken task to the run queue it ran from, or to another
         * CPU's if that CPU stopped and the task is not pinned to it. */
        const bool queued = sched_try_wake_task_on(best, best->assigned_cpu);
        if (refused != NULL) {
            sched_end_refused_task(refused);
            refused = NULL;
        }
        if (!queued) {
            /* It owns the mutex and nobody can free its slot yet. Release the
             * mutex for it. */
            refused = best;
            goto again;
        }
    } else {
        /* No waiters — just release. */
        mutex->owner = NULL;
        mutex->locked = 0;

        spin_unlock(&mutex->guard);
        if (refused != NULL) {
            sched_end_refused_task(refused);
        }
    }
    irq_restore(flags);
}

int pi_mutex_kill_detach(struct task *t)
{
    pi_mutex_t *mutex = t->wait_obj;
    if (!spin_trylock(&mutex->guard)) {
        return TASK_DETACH_BUSY;
    }

    struct task *prev = NULL;
    struct task *cur = mutex->wait_head;
    while (cur && cur != t) {
        prev = cur;
        cur = cur->next;
    }
    if (!cur) {
        /* wait_kind says linked, the queue says not: a bug elsewhere.
         * The caller reports it once, outside its locks. */
        spin_unlock(&mutex->guard);
        return TASK_DETACH_INCONSISTENT;
    }
    if (prev) {
        prev->next = t->next;
    } else {
        mutex->wait_head = t->next;
    }
    if (mutex->wait_tail == t) {
        mutex->wait_tail = prev;
    }
    t->next = NULL;
    t->wait_kind = TASK_WAIT_NONE;
    t->wait_obj = NULL;
    /* TERMINATED under the guard: no later pi_mutex_unlock can pick it. A
     * floor it gave the owner stays until the owner's last release. */
    t->state = TASK_TERMINATED;

    spin_unlock(&mutex->guard);
    return TASK_DETACH_DONE;
}

/*
 * Check if last lock operation detected priority inversion.
 */
int pi_mutex_inversion_detected(void)
{
    return last_inversion_flag;
}

/*
 * Get total priority inversion count.
 */
uint32_t pi_mutex_inversion_count(void)
{
    return total_inversions;
}
