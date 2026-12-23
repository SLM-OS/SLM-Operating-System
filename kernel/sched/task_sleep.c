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
#include "race_inject.h"
#include <stdbool.h>
#include <stdint.h>

/* Global sleep queue. Singly-linked via task->sleep_next. Unsorted —
 * we walk the whole list each tick (cost is bounded by MAX_TASKS and
 * sleeps are rare in bare-metal workloads). */
static struct task *sleep_queue_head = NULL;
static DEFINE_SPINLOCK(sleep_queue_lock);

#if defined(CONFIG_RACE_INJECT)
/* Point 501's filter (RI_S4_WAKE_IN_FLIGHT, test only), and what the held
 * waker saw: its CPU + 1 and the target's state when the delay ended
 * (0 = no delayed pass held the target). */
static struct task *task_sleep_ri_target;
static uint32_t task_sleep_ri_held_cpu1;
static uint32_t task_sleep_ri_state_after;

void task_sleep_ri_set_target(struct task *t)
{
    __atomic_store_n(&task_sleep_ri_held_cpu1, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&task_sleep_ri_state_after, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&task_sleep_ri_target, t, __ATOMIC_RELEASE);
}

bool task_sleep_ri_held(uint32_t *cpu, uint32_t *state_after)
{
    uint32_t c1 = __atomic_load_n(&task_sleep_ri_held_cpu1, __ATOMIC_ACQUIRE);
    *cpu = c1 ? c1 - 1u : 0u;
    *state_after = __atomic_load_n(&task_sleep_ri_state_after, __ATOMIC_RELAXED);
    return c1 != 0u;
}
#endif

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

/*
 * Leave the sleep wait (BLOCKED -> READY) for a task just taken off the
 * sleep queue. Caller holds sleep_queue_lock and, when this returns true,
 * queues the task with scheduler_wake_task() after dropping it, with
 * interrupts masked all the way (#1772).
 *
 * Only a task BLOCKED in this wait is woken (#1512). A linked sleeper
 * stays BLOCKED with TASK_WAIT_SLEEP while the lock is held: its wakers
 * run here, and task_kill / scheduler_terminate_task detach it under this
 * lock (task_sleep_kill_detach, #1147). Anything else found linked was
 * linked while it ran (what the #1505 misread did): running, terminated,
 * or blocked in another wait. It is only unlinked; made READY, it would be
 * queued a second time, queued after it terminated, or woken from a wait
 * that has not ended.
 *
 * task_wake_locked() sets in_transit before READY, so from here to the
 * enqueue a terminate or kill waits instead of marking the task TERMINATED
 * (#1241), and the slot of a task on the private wake list below cannot be
 * freed or reused.
 */
static bool sleep_leave_wait_locked(struct task *t)
{
    if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) != TASK_BLOCKED ||
        t->wait_kind != TASK_WAIT_SLEEP) {
        return false;
    }
    task_wake_locked(t);
    return true;
}

/* The caller must have interrupts masked, as scheduler_tick() does. Each
 * expired task is READY on no queue from the unlock below until
 * scheduler_wake_task() returns: a caller that is killed and preempted in
 * between never queues it, and the task is lost (#1772). */
void task_wake_sleepers(void)
{
    uint64_t now = timer_get_count();

    /* Collect expired sleepers under the lock, then wake them outside
     * the lock. Waking requires scheduler_wake_task which takes
     * rq_lock — don't nest locks. */
    struct task *to_wake = NULL;

#if defined(CONFIG_RACE_INJECT)
    struct task *ri_t = __atomic_load_n(&task_sleep_ri_target, __ATOMIC_ACQUIRE);
    bool ri_taken = false;
#endif

    irq_flags_t flags = spin_lock_irqsave(&sleep_queue_lock);
    struct task **link = &sleep_queue_head;
    while (*link) {
        struct task *t = *link;
        if (t->wake_time_ns <= now) {
            /* Detach from sleep queue, and leave the wait under the lock
             * (READY, then wait out any task_kill holding t->wait_lock,
             * #1147), so task_kill sees either a linked sleeper or a READY
             * task, never a detached BLOCKED one. */
            *link = t->sleep_next;
#if defined(CONFIG_RACE_INJECT)
            if (t == ri_t) {
                ri_taken = true;
            }
#endif
            if (!sleep_leave_wait_locked(t)) {
                t->sleep_next = NULL;
                t->wake_time_ns = 0;
                continue;
            }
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

#if defined(CONFIG_RACE_INJECT)
    /* Point 501: hold the window between taking the test's target off the
     * sleep queue and queueing this pass's tasks. Only the address and
     * `state` of the target are used: it need not be on the wake list. */
    if (ri_t && ri_taken) {
        uint32_t d0 = race_inject_delays(RI_S4_WAKE_IN_FLIGHT);
        RACE_INJECT_POINT(RI_S4_WAKE_IN_FLIGHT);
        if (race_inject_delays(RI_S4_WAKE_IN_FLIGHT) != d0) {
            __atomic_store_n(&task_sleep_ri_state_after,
                             (uint32_t)__atomic_load_n(&ri_t->state, __ATOMIC_ACQUIRE),
                             __ATOMIC_RELAXED);
            __atomic_store_n(&task_sleep_ri_held_cpu1, cpu_id() + 1u, __ATOMIC_RELEASE);
        }
    }
#endif

    /* Wake each expired task. scheduler_wake_task handles the run
     * queue re-entry; the state is already READY (set above). Each task
     * belongs to this pass until it is queued: it is on no queue, so
     * nothing else writes sleep_next or wake_time_ns, and in_transit keeps
     * a terminate away (sleep_leave_wait_locked). */
    while (to_wake) {
        struct task *t = to_wake;
        to_wake = t->sleep_next;
        t->sleep_next = NULL;
        t->wake_time_ns = 0;
        scheduler_wake_task(t);
    }
}

bool task_sleep_unlink(struct task *t)
{
    bool found = false;
    irq_flags_t flags = spin_lock_irqsave(&sleep_queue_lock);
    for (struct task **link = &sleep_queue_head; *link; link = &(*link)->sleep_next) {
        if (*link == t) {
            *link = t->sleep_next;
            t->sleep_next = NULL;
            t->wake_time_ns = 0;
            found = true;
            break;
        }
    }
    spin_unlock_irqrestore(&sleep_queue_lock, flags);
    return found;
}

#if defined(CONFIG_SWO_DIAG) || defined(ENABLE_BOOT_TESTS) || defined(CONFIG_RACE_INJECT)
bool task_sleep_queue_contains(const struct task *t)
{
    bool found = false;
    irq_flags_t flags = spin_lock_irqsave(&sleep_queue_lock);
    for (struct task *p = sleep_queue_head; p; p = p->sleep_next) {
        if (p == t) {
            found = true;
            break;
        }
    }
    spin_unlock_irqrestore(&sleep_queue_lock, flags);
    return found;
}
#endif

#if defined(ENABLE_BOOT_TESTS) || defined(CONFIG_RACE_INJECT)
void task_sleep_link_running_for_test(struct task *t, uint64_t deadline)
{
    /* What the #1505 misread did to a running task, minus the
     * TASK_BLOCKED (so the caller keeps running and can exit). */
    irq_flags_t flags = spin_lock_irqsave(&sleep_queue_lock);
    t->wake_time_ns = deadline;
    sleep_queue_add_locked(t);
    spin_unlock_irqrestore(&sleep_queue_lock, flags);
}
#endif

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
            /* READY, under the queue lock (#1147), and only for a task
             * asleep here (#1512: any other is only unlinked). */
            removed = sleep_leave_wait_locked(t);
            if (removed) {
                t->flags |= TASK_FLAG_SLEEP_WOKEN;  /* for task_backoff_sleep_ms */
            }
            break;
        }
        link = &(*link)->sleep_next;
    }

    if (!removed) {
        /* Not woken here: either the task was found and unlinked
         * but was not BLOCKED (#1512: a terminated sleeper; the pending
         * flag set below is harmless, task_destroy() zeroes flags), or
         * it is not (yet) on the sleep queue. Either it has not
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

    /* Interrupts stay masked until `t` is queued (#1772): it is READY on no
     * queue, and a waker killed and preempted here would never queue it. */
    spin_unlock(&sleep_queue_lock);
    if (removed) {
        scheduler_wake_task(t);
    }
    irq_restore(flags);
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
