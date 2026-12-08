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
 * Record that `task` now holds one more PI mutex; for a hand-off (`wake`),
 * also take it out of the wait (BLOCKED -> READY). Guard held.
 *
 * Under task->wait_lock (#1147): task_kill holds that lock while it reads
 * pi_mutexes_held and decides, so a task cannot gain a mutex between the
 * kill's "holds none" check and its TERMINATED store, and a kill that
 * already marked the task TERMINATED is seen here. Returns false, changing
 * nothing, for a killed task; a hand-off target is BLOCKED and linked, and
 * task_kill only reaches a linked task under this guard (pi_mutex_kill_detach),
 * so a hand-off always succeeds.
 */
static bool note_mutex_acquired(struct task *task, bool wake)
{
    spin_lock(&task->wait_lock.lock);
    if (task->state == TASK_TERMINATED) {
        spin_unlock(&task->wait_lock.lock);
        return false;
    }
    task->pi_mutexes_held++;
    if (wake) {
        task->wait_kind = TASK_WAIT_NONE;
        task->wait_obj = NULL;
        task->state = TASK_READY;
    }
    spin_unlock(&task->wait_lock.lock);
    return true;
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
        /* Priority inversion detected! Boost owner. */
        INFO("PI: Boosting task '%s' (pri %u->%u) for waiter '%s' (pri %u)",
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
        if (!note_mutex_acquired(self, false)) {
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

    if (!mutex->locked && note_mutex_acquired(self, false)) {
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
 */
void pi_mutex_unlock(pi_mutex_t *mutex)
{
    irq_flags_t flags = spin_lock_irqsave(&mutex->guard);

    struct task *owner = mutex->owner;

    if (owner) {
        /* Under wait_lock, like every change of the count (#1147). */
        spin_lock(&owner->wait_lock.lock);
        if (owner->pi_mutexes_held > 0) {
            owner->pi_mutexes_held--;
        }
        spin_unlock(&owner->wait_lock.lock);
        /* Drop the inherited priority with the last mutex held: what an
         * earlier-released mutex contributed can't be told apart from what
         * one still held does, and over-boosting is the safe side. */
        if (owner->pi_mutexes_held == 0 && owner->pi_priority != 0) {
            uint8_t boosted = owner->effective_priority;
            owner->pi_priority = 0;
            sched_refresh_effective_priority(owner);
            if (owner->effective_priority != boosted) {
                INFO("PI: Restoring task '%s' priority %u->%u",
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

        /* Counts the acquisition and sets READY under best->wait_lock. */
        (void)note_mutex_acquired(best, true);

        spin_unlock_irqrestore(&mutex->guard, flags);

        /* Re-add the woken task to the run queue so the scheduler can
         * dispatch it. scheduler_add_task_to_cpu handles NC memory
         * visibility and cross-CPU notification. */
        scheduler_add_task_to_cpu(best, best->assigned_cpu);
    } else {
        /* No waiters — just release. */
        mutex->owner = NULL;
        mutex->locked = 0;

        spin_unlock_irqrestore(&mutex->guard, flags);
    }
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
