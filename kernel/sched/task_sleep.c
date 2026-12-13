/*
 * task_sleep.c — Scheduler-blocking sleep primitive (#319).
 *
 * Before this change, sleep_ms (and therefore slm.sleep in Lua) was a
 * busy-wait that yielded in a CNTPCT polling loop. The calling task
 * stayed on its run queue the entire time, stealing scheduling slots
 * from genuinely-ready work and preventing the idle task from wfi'ing
 * to save power.
 *
 * This implementation provides a proper task_sleep_ms that:
 *
 *   1. Marks the calling task TASK_BLOCKED and adds it to a global
 *      sleep queue keyed on a CNTPCT deadline.
 *   2. Calls schedule() — the scheduler skips TASK_BLOCKED tasks so
 *      another ready task (or the idle task) runs.
 *   3. On each scheduler_tick, task_wake_sleepers() scans the queue
 *      and moves any expired task back to TASK_READY + its assigned
 *      CPU's run queue.
 *
 * Sleep queue is a global singly-linked list using task->sleep_next.
 * Concurrency: sleep_queue_lock is a plain cacheable spinlock,
 * acquired briefly on add/remove/scan. Never held across
 * schedule() or allocation.
 *
 * Field reuse: task->wake_time_ns is used to store the CNTPCT
 * deadline as a raw cycle count. The field name's "_ns" suffix
 * predates this implementation; converting cycles ↔ nanoseconds on
 * every tick would be needlessly expensive. Comparison against
 * timer_get_count() stays in native CNTPCT units.
 */

#include "task.h"
#include "sched.h"
#include "spinlock.h"
#include "lockdep.h"
#include "timer.h"
#include "debug.h"
#include <stdbool.h>
#include <stdint.h>

/* Global sleep queue. Singly-linked via task->sleep_next. Unsorted —
 * we walk the whole list each tick (cost is bounded by MAX_TASKS and
 * sleeps are rare in bare-metal workloads). */
static struct task *sleep_queue_head = NULL;
static DEFINE_SPINLOCK(sleep_queue_lock);

void task_sleep_init(void)
{
    sleep_queue_head = NULL;
}

/*
 * Enqueue task at the head of the sleep queue. Caller holds
 * sleep_queue_lock.
 */
static void sleep_queue_add_locked(struct task *task)
{
    task->sleep_next = sleep_queue_head;
    sleep_queue_head = task;
}

/*
 * backoff == false: task_sleep_ms. backoff == true: task_backoff_sleep_ms,
 * which sleeps even with a wake pending and hands both that wake and an
 * early wake during the sleep back as TASK_FLAG_WAKEUP_PENDING (#1104).
 */
static void sleep_ms_common(uint32_t ms, bool backoff)
{
    if (ms == 0) {
        return;
    }

    uint64_t freq = timer_get_frequency();
    if (freq == 0) {
        /* Fallback: timer not initialized yet — busy-wait loop at
         * early boot. Should not happen after scheduler_init. */
        return;
    }

    struct task *self = task_current();
    if (!self) {
        /* Called from non-task context (shouldn't happen). */
        return;
    }

    uint64_t deadline = timer_get_count() + (freq / 1000) * (uint64_t)ms;

    bool kept = false;
    irq_flags_t flags = spin_lock_irqsave(&sleep_queue_lock);
    /* #332: race-close check. If task_sleep_wake fired between this
     * task's caller deciding to sleep and reaching here, the wake
     * lands on TASK_FLAG_WAKEUP_PENDING (the task wasn't on the
     * sleep queue yet for the wake to remove). Consume the flag and
     * skip the actual sleep — the caller's condition is already met.
     * A back-off sleep sets the wake aside instead and sleeps: the
     * wake is for the caller's own wait, not for the lock it backs
     * off from. */
    if (self->flags & TASK_FLAG_WAKEUP_PENDING) {
        self->flags &= (uint8_t)~TASK_FLAG_WAKEUP_PENDING;
        if (!backoff) {
            spin_unlock_irqrestore(&sleep_queue_lock, flags);
            return;
        }
        kept = true;
    }
    /* Enter the wait (#1147): a task killed while it ran does not join the
     * sleep queue, where its deadline would make the reclaimed slot READY. */
    if (!task_block_begin(self, TASK_WAIT_SLEEP, NULL)) {
        spin_unlock_irqrestore(&sleep_queue_lock, flags);
        task_die_killed();
    }
    self->flags &= (uint8_t)~TASK_FLAG_SLEEP_WOKEN;
    self->wake_time_ns = deadline;
    sleep_queue_add_locked(self);
    spin_unlock_irqrestore(&sleep_queue_lock, flags);

    /* schedule() sees TASK_BLOCKED and picks a different runnable task
     * (or the idle task). We resume here after task_wake_sleepers
     * moves us back to TASK_READY and the scheduler re-dispatches us.
     *
     * Same race-window note as pi_mutex_lock: between the state flip
     * above (protected by the lock, then released) and schedule()
     * below, a synthetic tick could fire via coop_preempt_maybe_tick
     * — that would just run task_wake_sleepers, see our deadline
     * isn't met yet, and leave us alone. Safe. */
    LOCKDEP_MIGHT_SLEEP("task_sleep_ms");
    schedule();

    if (backoff) {
        /* TASK_FLAG_SLEEP_WOKEN: task_sleep_wake, not the deadline,
         * ended this sleep. Recorded under the lock by the waker, so it
         * holds however late this task runs again. */
        flags = spin_lock_irqsave(&sleep_queue_lock);
        if (kept || (self->flags & TASK_FLAG_SLEEP_WOKEN)) {
            self->flags |= TASK_FLAG_WAKEUP_PENDING;
        }
        self->flags &= (uint8_t)~TASK_FLAG_SLEEP_WOKEN;
        spin_unlock_irqrestore(&sleep_queue_lock, flags);
    }
}

void task_sleep_ms(uint32_t ms)
{
    sleep_ms_common(ms, false);
}

void task_backoff_sleep_ms(uint32_t ms)
{
    sleep_ms_common(ms, true);
}

void task_wake_sleepers(void)
{
    uint64_t now = timer_get_count();

    /* Collect expired sleepers under the lock, then wake them outside
     * the lock. Waking requires scheduler_add_task which takes
     * rq_lock — don't nest locks. */
    struct task *to_wake = NULL;

    irq_flags_t flags = spin_lock_irqsave(&sleep_queue_lock);
    struct task **link = &sleep_queue_head;
    while (*link) {
        struct task *t = *link;
        if (t->wake_time_ns <= now) {
            /* Detach from sleep queue, and leave the wait under the lock
             * (task_wake_locked: READY, then wait out any task_kill holding
             * t->wait_lock, #1147), so task_kill sees either a linked
             * sleeper or a READY task, never a detached BLOCKED one. */
            *link = t->sleep_next;
            task_wake_locked(t);
            /* Reuse sleep_next to build a private wake list (the task
             * is no longer on the sleep queue, so sleep_next is free
             * to repurpose briefly). */
            t->sleep_next = to_wake;
            to_wake = t;
        } else {
            link = &t->sleep_next;
        }
    }
    spin_unlock_irqrestore(&sleep_queue_lock, flags);

    /* Wake each expired task. scheduler_add_task handles the run
     * queue re-entry; the state is already READY (set above). */
    while (to_wake) {
        struct task *t = to_wake;
        to_wake = t->sleep_next;
        t->sleep_next = NULL;
        t->wake_time_ns = 0;
        scheduler_add_task(t);
    }
}

void task_sleep_wake(struct task *t)
{
    if (!t) {
        return;
    }

    bool removed = false;

    irq_flags_t flags = spin_lock_irqsave(&sleep_queue_lock);

    /* Walk the singly-linked sleep_queue looking for `t`. */
    struct task **link = &sleep_queue_head;
    while (*link) {
        if (*link == t) {
            *link = t->sleep_next;
            t->sleep_next = NULL;
            t->wake_time_ns = 0;
            task_wake_locked(t);                /* READY, under the queue lock (#1147) */
            t->flags |= TASK_FLAG_SLEEP_WOKEN;  /* for task_backoff_sleep_ms */
            removed = true;
            break;
        }
        link = &(*link)->sleep_next;
    }

    if (!removed) {
        /* Task is not (yet) on the sleep queue. Either it has not
         * reached task_sleep_ms's enqueue critical section, or it has
         * already been woken by a previous task_sleep_wake / by
         * deadline expiry. In the first case, set the pending flag so
         * the upcoming task_sleep_ms returns immediately. In the
         * second case, the flag set is harmless — the task is awake
         * and not about to call task_sleep_ms; the flag would only
         * affect a *next* task_sleep_ms call from this task, which is
         * a fresh sleep request that the caller is responsible for
         * sequencing.
         *
         * The single-pending-bit shape is sufficient for the current
         * single-consumer (hailo control): the consumer guarantees at
         * most one in-flight wake per sleep cycle. If a future
         * consumer needs multi-wake counting, this becomes a counter
         * instead of a flag. */
        t->flags |= TASK_FLAG_WAKEUP_PENDING;
    }

    spin_unlock_irqrestore(&sleep_queue_lock, flags);

    if (removed) {
        scheduler_add_task(t);
    }
}

int task_sleep_kill_detach(struct task *t)
{
    if (!spin_trylock(&sleep_queue_lock)) {
        return TASK_DETACH_BUSY;
    }
    bool found = false;
    struct task **link = &sleep_queue_head;
    while (*link) {
        if (*link == t) {
            *link = t->sleep_next;
            found = true;
            break;
        }
        link = &(*link)->sleep_next;
    }
    if (found) {
        t->sleep_next = NULL;
        t->wake_time_ns = 0;
        t->wait_kind = TASK_WAIT_NONE;
        t->wait_obj = NULL;
        /* TERMINATED under sleep_queue_lock: task_wake_sleepers and
         * task_sleep_wake only wake tasks they find on the queue. */
        t->state = TASK_TERMINATED;
    }
    spin_unlock(&sleep_queue_lock);
    /* Not on the queue although wait_kind says so: the caller reports it
     * once, outside its locks. */
    return found ? TASK_DETACH_DONE : TASK_DETACH_INCONSISTENT;
}
