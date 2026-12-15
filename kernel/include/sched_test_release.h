/*
 * sched_test_release.h - release a task a test queued with
 * scheduler_add_task() (#1396). Test code only.
 *
 * Since #1396 the add wakes an idle target CPU at once (SGI_RESCHED), so
 * the target may already have picked the task before the test removes it.
 * The old fake free (`t->id = 0`) then handed a running task's slot and
 * stack to the next task_create, and the target CPU stopped on the
 * switch_to SP check ("SP is outside current task's stack").
 * scheduler_terminate_task() dequeues a queued task or marks a picked one
 * TERMINATED, and task_destroy() waits for on_cpu == 0 before it reclaims
 * the slot. Call with IRQs on and no rq_lock held: task_destroy may wait
 * for another CPU to switch the task out.
 */
#ifndef SLMOS_SCHED_TEST_RELEASE_H
#define SLMOS_SCHED_TEST_RELEASE_H

#include "sched.h"
#include "task.h"

static inline void sched_test_release(struct task *t)
{
    scheduler_terminate_task(t);
    task_destroy(t);
}

#endif /* SLMOS_SCHED_TEST_RELEASE_H */
