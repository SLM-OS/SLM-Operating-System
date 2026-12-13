/*
 * pd_race_points.h - RACE_INJECT point ids of the preempt_disabled[] work
 * (#1284, #1287; range 200-299 of race_inject.h). Each point is empty
 * unless the kernel is built with RACE_INJECT=ON and a test arms it.
 *
 * The C points sit in kernel/sched/sched.c and kernel/sched/task.c, the
 * trampoline points in kernel/arch/arm64/vectors.S (which includes this
 * header), the read-gap point in kernel/tests/test_scheduler.c.
 */
#ifndef PD_RACE_POINTS_H
#define PD_RACE_POINTS_H

/* schedule(), switch path: switch_to() returned, before now_cpu is read.
 * preempt_disabled[cpu] is 1, IRQs as the incoming task saved them. */
#define RI_S1_RESUME            200
/* schedule(): now_cpu read, before the clear (flag still 1). */
#define RI_S1_CLEAR             201
/* schedule(): the switch window, after rq_unlock_irqrestore, before the
 * stack check and switch_to() (flag 1; the outgoing task is READY on the
 * queue with on_cpu 1, so a thief or a mover can take it now). */
#define RI_S1_WINDOW            202
/* resched_trampoline: after `bl schedule`, before IRQs are masked again. */
#define RI_S1_TRAMP_AFTER       203
/* resched_trampoline: flag set and IRQs unmasked, before `bl schedule`. */
#define RI_S1_TRAMP_BEFORE      204
/* task_entry_trampoline: a new task's first run, before its clear. */
#define RI_S1_FIRST_RUN         205
/* test_scheduler.c: between the worker's cpu_id() read and its flag read
 * (the old unpinned test shape, or the masked one under test). */
#define RI_S1_PDM_READ_GAP      206
/* schedule(): no-switch return, after the unlock. */
#define RI_S1_EARLY_RETURN      207
/* Mutation runs only (#1242 pin removed): between the unmasked cpu_id()
 * read and the mask. Not in the committed code. */
#define RI_S1_PIN_GAP           208
/* sched_try_steal(): the victim's flag read 0, before its deque lock. */
#define RI_S1_STEAL_AFTER_PD    209

#if defined(CONFIG_RACE_INJECT) && !defined(__ASSEMBLER__)
#include <stdint.h>
/* sched_try_steal() (sched.c), RACE_INJECT builds only: steals per thief
 * CPU of a task whose on_cpu was still 1 when it was taken, i.e. while the
 * CPU that last ran it was inside its switch window switching it out (the
 * thief then defers the switch-in, ADR 0008). Evidence counter for the
 * #1284 steal forcing tests; not in production images. */
extern volatile uint32_t pd_ri_steal_oncpu[];
#endif

#endif /* PD_RACE_POINTS_H */
