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
    self->flags &= (uint8_t)~TASK_FLAG_SLEEP_WOKEN;
    self->wake_time_ns = deadline;
    sleep_queue_add_locked(self);
    self->state = TASK_BLOCKED;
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
            /* Detach from sleep queue */
            *link = t->sleep_next;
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
    /* Point 501: hold the window in which the expired tasks are off the
     * sleep queue but not yet woken, only when it holds the test's target. */
    struct task *ri_t = __atomic_load_n(&task_sleep_ri_target, __ATOMIC_ACQUIRE);
    for (struct task *p = to_wake; ri_t && p; p = p->sleep_next) {
        if (p == ri_t) {
            uint32_t d0 = race_inject_delays(RI_S4_WAKE_IN_FLIGHT);
            RACE_INJECT_POINT(RI_S4_WAKE_IN_FLIGHT);
            if (race_inject_delays(RI_S4_WAKE_IN_FLIGHT) != d0) {
                __atomic_store_n(&task_sleep_ri_state_after,
                                 (uint32_t)__atomic_load_n(&ri_t->state, __ATOMIC_ACQUIRE),
                                 __ATOMIC_RELAXED);
                __atomic_store_n(&task_sleep_ri_held_cpu1, cpu_id() + 1u, __ATOMIC_RELEASE);
            }
            break;
        }
    }
#endif

    /* Wake each expired task. scheduler_add_task handles the run
     * queue re-entry; set state first so the scheduler accepts the
     * task.
     *
     * #1512: a task here is off the sleep queue, so task_sleep_unlink()
     * in task_exit() cannot find it. Only TASK_BLOCKED is woken, by a
     * compare-and-swap BLOCKED -> READY. If scheduler_terminate_task()
     * stored TERMINATED first, the CAS fails and the terminated task is
     * left alone. Before this, a task linked while running (the #1505
     * misread) that exited in this window was set READY and queued after
     * it had terminated.
     *
     * Ownership: nothing is written to a task before its CAS succeeds; a
     * task whose CAS fails may already be terminated, destroyed or reused.
     * The next pointer of the private list is read before the CAS. After
     * a successful CAS the task is READY and on no run queue, so until
     * scheduler_add_task() queues it nothing else writes sleep_next or
     * wake_time_ns: schedule() re-queues only a RUNNING current, so a
     * sleeper still on its CPU switches out without being queued and
     * cannot return from sleep_ms_common() to relink itself; its wake
     * now belongs to this pass alone (a task_sleep_wake() of it finds
     * it off the sleep queue).
     *
     * Not closed (reachable by an ordinary expired sleeper that another
     * CPU ends with scheduler_terminate_task(), e.g. the workloads reaper
     * or test cleanup; #1505's fix does not remove them; filed on #1500):
     * (a) The CAS wins, then the terminate lands before the enqueue.
     *     scheduler_add_task() rechecks state != TASK_READY (sched.c), so
     *     the window runs from that check to the enqueue under rq_lock: a
     *     TERMINATED task is queued and can be picked. This is the general
     *     READY-in-transit case of scheduler_terminate_task(), not
     *     closable here without taking rq_lock.
     * (b) The task is terminated, destroyed and its slot reused by a new
     *     task N before this loop reaches it. The loop reads N's
     *     sleep_next as the rest of its private list (task_create() sets
     *     it to NULL; task_destroy() leaves it):
     *     - N not asleep (sleep_next NULL): the rest of the private list
     *       is dropped. Those tasks are BLOCKED, off the sleep queue, and
     *       nothing wakes them again.
     *     - N asleep: sleep_next is N's link in the live sleep queue. N
     *       and the sleepers behind it are woken before their deadline
     *       (their CAS succeeds) while still linked, and their sleep_next
     *       is cleared, cutting the queue behind them.
     *     - N BLOCKED on another wait (pi_mutex, a wait queue, input):
     *       the CAS BLOCKED -> READY succeeds on N, and N is queued
     *       although its wait has not ended. */
    while (to_wake) {
        struct task *t = to_wake;
        to_wake = t->sleep_next;
        task_state_t expected = TASK_BLOCKED;
        if (!__atomic_compare_exchange_n(&t->state, &expected, TASK_READY, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            continue;
        }
        t->sleep_next = NULL;
        t->wake_time_ns = 0;
        scheduler_add_task(t);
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

#if defined(CONFIG_SWO_DIAG) || defined(ENABLE_BOOT_TESTS)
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

#if defined(ENABLE_BOOT_TESTS)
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
            t->flags |= TASK_FLAG_SLEEP_WOKEN;  /* for task_backoff_sleep_ms */
            /* #1512: same rule as task_wake_sleepers(): only a BLOCKED
             * task is made READY (a sleeper ended by
             * scheduler_terminate_task() and not yet destroyed is only
             * unlinked). CAS against a concurrent terminate. */
            task_state_t expected = TASK_BLOCKED;
            removed = __atomic_compare_exchange_n(&t->state, &expected, TASK_READY,
                                                  false, __ATOMIC_ACQ_REL,
                                                  __ATOMIC_ACQUIRE);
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

    spin_unlock_irqrestore(&sleep_queue_lock, flags);

    if (removed) {
        scheduler_add_task(t);
    }
}
