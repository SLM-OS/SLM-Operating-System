/*
 * kill_defer.h — sections a kill waits for (#1636, #1641).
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
 * returning, so the kill still happens, after the release. Prompts, session
 * open and configure, `slm gpu profile`, model load and unload run in one.
 *
 * Outside a section task_kill_deferring() is task_kill(). A task with a kill
 * pending cannot open a section: kill_defer_enter() returns false and the
 * caller must take nothing. The decision between "inside" and "kill now" is
 * one compare-and-swap on a per-slot word, so a task entering a section and
 * a kill racing it agree on one of the two.
 *
 * The wait is bounded (#1641). A task that has not left its section within
 * KILL_DEFER_WAIT_MS, or the longer bound the section declared with
 * kill_defer_set_bound_ms(), is stopped with task_kill() after all, with a
 * [WARN] line on the console. Its cleanup does not run. What can be given
 * back from outside is, by rust_slm_recover_killed(): the prompt gate, the
 * registry lock, and the session's slot, which then refuses prompts with
 * SLM_ERR_NEEDS_RELOAD until it is closed. The session's memory, and a GPU
 * program lock held at that moment, are lost until a reboot.
 *
 * What a section does not cover:
 *   - task_kill() itself, scheduler_terminate_task() and task_destroy() on a
 *     running task stop it at once, inside a section too. The user-facing
 *     kills go through task_kill_deferring(); kernel code that may end a
 *     prompt task should as well.
 *   - A pi_mutex. A task that already held one when it opened its section is
 *     refused at once (TASK_KILL_HOLDS_LOCK), as task_kill() does, and its
 *     prompt goes on. One taken inside the section only delays the forced
 *     stop: if it is still held a second after the bound, the kill returns
 *     TASK_KILL_PENDING and the request stays.
 *
 * What nobody can give back from outside goes into a section opened with
 * kill_defer_enter_unforced() (#1869, #1871): a kill that is out of time
 * leaves its task alone and returns TASK_KILL_PENDING. Only for a section
 * that ends by itself.
 *
 * A "taken" mark that must not outlive its task is better not left to the
 * task's cleanup callback: a killer or reaper that is itself killed on the
 * way loses that. Store kill_defer_task_token() in the mark and ask
 * kill_defer_task_gone() where it is read (bg_task.c, model_preload.c).
 */

#ifndef KILL_DEFER_H
#define KILL_DEFER_H

#include <stdbool.h>
#include <stdint.h>

struct task;

/* task_kill_deferring() results beside task_kill()'s TASK_KILL_*. */
/* The task is still in its section and could not be stopped by force either
 * (it holds a pi_mutex, or did not settle); it ends when it leaves it. */
#define TASK_KILL_PENDING   -8
/* The task did not leave its section in time and was stopped without its
 * cleanup. It is gone. */
#define TASK_KILL_FORCED    1

/* How long task_kill_deferring() waits for a task to leave its section
 * before it stops it by force. A prompt stops before its next forward step:
 * tens of milliseconds on a Pi 5 CPU, a few hundred for the largest model on
 * a Jetson CPU. `kill <pid> <ms>` waits another time. */
#ifndef KILL_DEFER_WAIT_MS
#define KILL_DEFER_WAIT_MS  5000u
#endif

/* Open a section on the current task. Returns false, changing nothing, if a
 * kill is pending: the caller must take nothing and return; the kill ends the
 * task shortly. Sections nest; only the outermost exit acts. Task context. */
bool kill_defer_enter(void);

/* Close the current task's section. If a kill was requested meanwhile and
 * this is the outermost section, does not return: the task ends here
 * (task_exit()). Call it only once everything the section took is released. */
void kill_defer_exit(void);

/* The same, for a section that a kill never stops by force, however long it
 * takes: it holds a pi_mutex of its own. Close it with
 * kill_defer_exit_unforced(). Nests, also inside a plain section, whose rest
 * can be stopped by force again. */
bool kill_defer_enter_unforced(void);
void kill_defer_exit_unforced(void);

/* Whether a kill is pending for the current task. Cheap: one load. */
bool kill_defer_requested(void);

/* The current section may go `ms` without polling kill_defer_requested() and
 * still be healthy (a GPU step that times out and recovers by itself): a kill
 * waits at least that long before it stops the task by force. Until the
 * section ends. No effect outside one. */
void kill_defer_set_bound_ms(uint32_t ms);

/* Names the calling task for a resource it takes, so that another task can
 * tell later that the holder is gone: never 0, UINT64_MAX with no current
 * task (early boot). */
#define KILL_DEFER_NO_TASK  UINT64_MAX
uint64_t kill_defer_task_token(void);

/* The same name for another task: `t` with the generation its creator read
 * right after creating it (before the task could end and its slot be used
 * again). KILL_DEFER_NO_TASK if `t` is not a task slot. Reads nothing of
 * the task. */
uint64_t kill_defer_task_token_of(const struct task *t, uint32_t generation);

/* The same for `t`, a task that the caller created and has not queued yet. */
uint64_t kill_defer_token_of(const struct task *t);

/* Whether the task `token` names never runs again: its slot was reclaimed,
 * or it is terminated and off its CPU. False for 0 and KILL_DEFER_NO_TASK. */
bool kill_defer_task_gone(uint64_t token);

/* Kill `t` (generation as read at lookup, as for task_kill()). Outside a
 * section: task_kill(). Inside one: request the kill and wait up to
 * KILL_DEFER_WAIT_MS (or the section's bound, if longer) for the task to
 * leave the section and end, then stop it by force. Returns TASK_KILL_OK once
 * its slot is reclaimed, TASK_KILL_FORCED if that took force,
 * TASK_KILL_PENDING, or task_kill()'s result. Sleeps: task context, no lock
 * held. */
int task_kill_deferring(struct task *t, uint32_t generation);

/* The same with another wait; 0 means KILL_DEFER_WAIT_MS. The section's own
 * bound still applies if it is longer. */
int task_kill_deferring_wait(struct task *t, uint32_t generation, uint32_t wait_ms);

#if defined(ENABLE_BOOT_TESTS)
/* Tests: the default wait, which then also overrides longer section bounds;
 * 0 puts back KILL_DEFER_WAIT_MS and the bounds. */
void kill_defer_set_wait_ms_for_test(uint32_t ms);
/* Tests: whether `t` (that generation) is inside a section / has a kill
 * pending. */
bool kill_defer_in_section_for_test(const struct task *t, uint32_t generation);
bool kill_defer_pending_for_test(const struct task *t, uint32_t generation);
/* Tests: hold a killer between its claim and its task_kill(); whether one is
 * held there. */
void kill_defer_hold_claim_for_test(bool on);
bool kill_defer_claim_held_for_test(void);
/* Tests: call `hook` once, between the two looks that the next
 * kill_defer_task_gone() takes at a slot that is in use. NULL takes it back. */
void kill_defer_gone_hook_for_test(void (*hook)(void));
#endif

#endif /* KILL_DEFER_H */
