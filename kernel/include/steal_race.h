/*
 * steal_race.h - work-stealing race reproductions (scheduler-correctness
 * gauntlet, epic #1365, component S2: #1216, #139, #1210, #1122).
 *
 * RACE_INJECT point ids for the steal path (range 300-399, see
 * race_inject.h) and, with RACE_INJECT=ON only, counters that show a
 * reproduction reached its racing window. With RACE_INJECT=OFF the points
 * are empty macros and nothing below the ids is declared, so production
 * images are unchanged.
 */
#ifndef SLMOS_STEAL_RACE_H
#define SLMOS_STEAL_RACE_H

#include <stdint.h>
#include "race_inject.h"

/* Thief side, sched_try_steal: after the preempt_disabled[victim] early-out
 * passed (the thief read the flag as 0), before it locks the victim's
 * deque. A delay here lets the victim enter its switch window after the
 * thief's read (#1216's latent mid-switch steal). */
#define RI_S2_STEAL_AFTER_PD    301u

/* Victim side, schedule(): inside the switch window, after rq_unlock and
 * before switch_to. `current` is back on the run queue as READY with its
 * context not yet saved (on_cpu still 1). */
#define RI_S2_SWITCH_WINDOW     302u

/* pi_mutex_lock: after the guard is dropped with the caller queued as a
 * waiter (TASK_BLOCKED) and before it calls schedule(). The caller is
 * still running; an unlock in this window makes it READY and stealable
 * (#1122). */
#define RI_S2_PI_BLOCK_WINDOW   310u

/* task_current(): between the cpu_id() load and the current_task[cpu]
 * load. A tick in this window, then a steal, resumes the caller on another
 * CPU with the old CPU's id (#1505; seen as task_exit terminating another
 * task and "task_exit: schedule returned!" in test_pi_mutex_waiter_steal
 * on x86-64). */
#define RI_S2_TASK_CURRENT      320u

#if defined(CONFIG_RACE_INJECT)
struct steal_race_counts {
    uint32_t steal_on_cpu;      /* steals accepted while candidate->on_cpu was 1 */
    uint32_t steal_current;     /* ... of which candidate was still the victim's current */
};
/* Totals since boot (the caller takes deltas). */
void steal_race_snapshot(struct steal_race_counts *out);
#endif

#endif /* SLMOS_STEAL_RACE_H */
