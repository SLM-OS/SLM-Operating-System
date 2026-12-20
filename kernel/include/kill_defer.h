/*
 * kill_defer.h — sections a kill waits for (#1636).
 *
 * A task killed with task_kill() stops at its next schedule() and runs none
 * of its own code again: the Rust runtime is built with panic=abort, so no
 * destructor runs either. An SLM prompt holds the one-prompt gate, its
 * session (the session is out of its slot, on the prompt's stack), its heap
 * (scratch buffers, and with a real model what the session allocates) and,
 * during a forward step, the model registry lock. Killed in the middle, it
 * kept all of them until a reboot, and every later prompt was refused.
 *
 * A kill-deferred section closes that. The current task opens one with
 * kill_defer_enter() before it takes anything and closes it with
 * kill_defer_exit() after it released everything, by the same return path
 * a normal end, an error or `slm stop` takes. task_kill_deferring(), the
 * kill behind the shell's `kill` and Lua's slm.task_kill, does not stop a
 * task inside a section: it records the request, which
 * kill_defer_requested() reports (the prompt polls it before every forward
 * step and stops as for `slm stop`), and waits for the task to leave the
 * section. kill_defer_exit() then ends the task (task_exit()) instead of
 * returning, so the kill still happens, after the release.
 *
 * Outside a section task_kill_deferring() is task_kill(). A task with a kill
 * pending cannot open a section: kill_defer_enter() returns false and the
 * caller must take nothing. The decision between "inside" and "kill now" is
 * one compare-and-swap on a per-slot word, so a task entering a section and
 * a kill racing it agree on one of the two.
 *
 * What a section does not cover:
 *   - task_kill() itself, scheduler_terminate_task() and task_destroy() on a
 *     running task stop it at once, inside a section too. The user-facing
 *     kills go through task_kill_deferring(); kernel code that may end a
 *     prompt task should as well.
 *   - A task that never leaves its section (its token callback blocks for
 *     good) is never killed. task_kill_deferring() returns TASK_KILL_PENDING
 *     after KILL_DEFER_WAIT_MS and the request stays: the task ends when it
 *     leaves the section.
 *   - A task inside a section that still holds a pi_mutex when it reaches
 *     kill_defer_exit() is not killed, as task_kill() refuses such a task:
 *     the request is dropped with a WARN, so the prompt has stopped (as for
 *     slm stop) but the task lives on. The check is made only at the exit
 *     (#1641).
 *   - Kills of a task between sections (slm session configure, load, unload)
 *     are not deferred (#1641).
 */

#ifndef KILL_DEFER_H
#define KILL_DEFER_H

#include <stdbool.h>
#include <stdint.h>

struct task;

/* task_kill_deferring() result beside task_kill()'s TASK_KILL_*: the task is
 * in a section and has not left it within the wait; it ends when it does. */
#define TASK_KILL_PENDING   -8

/* How long task_kill_deferring() waits for a task to leave its section. A
 * prompt stops before its next forward step: tens of milliseconds on a Pi 5
 * CPU, a few hundred for the largest model on a Jetson CPU. */
#define KILL_DEFER_WAIT_MS  5000u

/* Open a section on the current task. Returns false, changing nothing, if a
 * kill is pending: the caller must take nothing and return; the kill ends the
 * task shortly. Sections nest; only the outermost exit acts. Task context. */
bool kill_defer_enter(void);

/* Close the current task's section. If a kill was requested meanwhile and
 * this is the outermost section, does not return: the task ends here
 * (task_exit()). Call it only once everything the section took is released. */
void kill_defer_exit(void);

/* Whether a kill is pending for the current task. Cheap: one load. */
bool kill_defer_requested(void);

/* Kill `t` (generation as read at lookup, as for task_kill()). Outside a
 * section: task_kill(). Inside one: request the kill and wait up to
 * KILL_DEFER_WAIT_MS for the task to leave the section and end. Returns
 * TASK_KILL_OK once its slot is reclaimed, TASK_KILL_PENDING if it is still
 * in the section, else task_kill()'s result. Sleeps: task context, no lock
 * held. */
int task_kill_deferring(struct task *t, uint32_t generation);

#if defined(ENABLE_BOOT_TESTS)
/* Tests: the wait of task_kill_deferring(); 0 puts back KILL_DEFER_WAIT_MS. */
void kill_defer_set_wait_ms_for_test(uint32_t ms);
/* Tests: whether `t` (that generation) is inside a section / has a kill
 * pending. */
bool kill_defer_in_section_for_test(const struct task *t, uint32_t generation);
bool kill_defer_pending_for_test(const struct task *t, uint32_t generation);
#endif

#endif /* KILL_DEFER_H */
