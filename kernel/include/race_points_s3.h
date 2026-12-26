/*
 * race_points_s3.h - RACE_INJECT point ids of the migration and task
 * lifecycle component (scheduler-correctness gauntlet S3, epic #1365).
 *
 * The S3 range is 400-499 (race_inject.h). Each id names one racing point;
 * the reproductions in kernel/tests/test_sched_lifecycle.c arm them.
 */
#ifndef SLMOS_RACE_POINTS_S3_H
#define SLMOS_RACE_POINTS_S3_H

#include "race_inject.h"

/* sched_migrate_task: after the unlocked read of task->assigned_cpu, before
 * the run-queue locks are taken (#1241). */
#define RI_S3_MIGRATE_SNAPSHOT   400u

/* pi_mutex_lock slow path: the caller has decided to block (guard held,
 * IRQs masked) but has not yet written TASK_BLOCKED (#1147: a kill that
 * lands just before the caller blocks). */
#define RI_S3_PI_LOCK_BLOCK      401u

/* task_kill: wait_lock held (after the inspect barrier), state and the
 * pi_mutex count read, before it acts on them (sched-1 S3 r3: a waker,
 * blocker or pi_mutex locker racing a kill's decision). */
#define RI_S3_KILL_DECIDE        402u

/* scheduler_add_task_to_cpu: the task's READY state checked, before
 * rq_lock is taken (a wake's enqueue racing a terminate). */
#define RI_S3_ENQUEUE_CHECKED    403u

/* sched_migrate_task: wait_lock and both rq_locks held, the task read as
 * BLOCKED (or TERMINATED), before its assigned_cpu hint is written. */
#define RI_S3_MIGRATE_HINT       404u

/* sched_migrate_task, task already on the target CPU by its snapshot:
 * rq_lock[old_cpu] held, in_transit read, before assigned_cpu is re-read
 * (a mover landing the task on a third CPU in between). */
#define RI_S3_MIGRATE_SAMECPU    405u

/* schedule(), work stealing: sched_try_steal has taken a task off the
 * victim's queue (in_transit set) and released rq_lock[victim], before
 * this CPU's rq_lock is taken to queue it (a terminate racing the steal). */
#define RI_S3_STEAL_IN_HAND      406u

/* sched_rebalance_tick: the candidate taken off the busy CPU's queue
 * (in_transit set) and rq_lock[busy] released, before
 * scheduler_add_task_to_cpu queues it on the idle CPU. */
#define RI_S3_REBALANCE_IN_HAND  407u

/* cpu_par.c post(): the owner has taken a sleeping worker's `asleep`, before
 * it wakes the worker (#1772: the owner killed in between). */
#define RI_S3_PAR_WAKE           408u

/* add_to_cpu_queue_locked: the task is linked, in_transit still set. */
#define RI_S3_ENQUEUE_LINKED     409u

#endif /* SLMOS_RACE_POINTS_S3_H */
