/*
 * sched_test_release.h - release a task a test queued with
 * scheduler_add_task() (#1396). Test code only.
 *
 * Since #1396 the add wakes an idle target CPU at once (SGI_RESCHED), so
 * the target may already have picked the task before the test removes it,
 * and a picked nop task may already have exited and been reaped by that
 * CPU's zombie reaper (task_destroy_gen, which bumps the slot generation).
 * The old fake free (`t->id = 0`, or a hand-set TASK_TERMINATED plus
 * task_destroy) handed a running task's slot and stack to the next
 * task_create, and the target CPU stopped on the switch_to SP check ("SP is
 * outside current task's stack").
 *
 * Use: `struct sched_test_held h = sched_test_hold(t);` before the add,
 * then `sched_test_release(h);` with IRQs on and no rq_lock held, after
 * the test has removed the task (task_destroy_gen may wait for another
 * CPU to switch the task out).
 *
 * sched_test_release() does nothing when the slot's generation moved (the
 * reaper already reclaimed it, and the slot may hold a new task). Otherwise
 * scheduler_terminate_task() dequeues a queued task or marks a picked one
 * TERMINATED, and task_destroy_gen() waits for on_cpu == 0 and reclaims the
 * slot only if it still holds the same occupant (#1213). Left open: the
 * reaper reclaiming the slot and a task_create on another CPU reusing it
 * between the generation check and the terminate. In a test only the test's
 * own CPU creates tasks, and it is here.
 */
#ifndef SLMOS_SCHED_TEST_RELEASE_H
#define SLMOS_SCHED_TEST_RELEASE_H

#include <stdint.h>
#include "sched.h"
#include "task.h"

struct sched_test_held {
    struct task *t;
    uint32_t gen;
};

static inline struct sched_test_held sched_test_hold(struct task *t)
{
    struct sched_test_held h = { t, 0u };
    if (t) {
        h.gen = __atomic_load_n(&t->generation, __ATOMIC_ACQUIRE);
    }
    return h;
}

static inline void sched_test_release(struct sched_test_held h)
{
    if (!h.t) {
        return;
    }
    if (__atomic_load_n(&h.t->generation, __ATOMIC_ACQUIRE) != h.gen) {
        return;
    }
    scheduler_terminate_task(h.t);
    (void)task_destroy_gen(h.t, h.gen);
}

#endif /* SLMOS_SCHED_TEST_RELEASE_H */
