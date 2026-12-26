/*
 * bg_task.h - one background task at a time, released on a kill too (#1871)
 *
 * A shell command that starts a diagnostic task (`nvgpu cold race`,
 * `nvgpu oplib vmrace`, `thermal log`) must refuse a second start while the
 * first runs. A plain "running" flag that the task clears at its end stays
 * set when the task is killed, and the command is refused until a reboot.
 * Here the state goes back to BG_IDLE on every way the task can end: its own
 * end (bg_task_end, bg_task_end_if_stopping, or a plain return) or a kill:
 * the state names the task it belongs to, and counts as BG_IDLE once that
 * task is gone.
 *
 *   IDLE --launch--> STARTING --> RUNNING --end or kill--> IDLE
 *                       |            |  ^
 *                       +---stop-----+  | resume
 *                                    v  |
 *                                  STOPPING --end or kill--> IDLE
 */

#ifndef BG_TASK_H
#define BG_TASK_H

#include <stdbool.h>
#include <stdint.h>
#include "task.h"

enum bg_state {
    BG_IDLE = 0,
    BG_STARTING,        /* a command is creating the task */
    BG_RUNNING,
    BG_STOPPING,        /* asked to end; still running */
};

/* Zero-initialized: BG_IDLE. */
struct bg_task {
    uint64_t word;      /* enum bg_state and its task; bg_task.c only, atomic */
};

/* bg_task_launch() results. */
#define BG_OK        0
#define BG_BUSY     -1  /* one is running already (or the caller is being killed) */
#define BG_NO_TASK  -2  /* task_create() failed */
#define BG_NO_CPU   -3  /* the CPU does not run */

/* Start `entry(arg)` as task `name` on `cpu`, unless one runs already.
 * `prepare` (or NULL) runs once the start is certain to be the only one and
 * before the task exists: reset what the task shares with the command there.
 * Task context. */
int bg_task_launch(struct bg_task *bg, const char *name, task_entry_t entry, void *arg,
                   uint32_t cpu, void (*prepare)(void));

/* Ask the task to end. Nothing if none runs. */
void bg_task_stop(struct bg_task *bg);

/* Take a stop back, if the task has not acted on it yet. True if a task runs
 * on after this call; false if none does. */
bool bg_task_resume(struct bg_task *bg);

/* Not BG_IDLE. */
bool bg_task_active(const struct bg_task *bg);

/* For the task: whether it was asked to end. */
bool bg_task_stopping(const struct bg_task *bg);

/* For the task, as the last thing it does with anything it shares with the
 * command: the next launch may start at once. */
void bg_task_end(struct bg_task *bg);

/* For the task: bg_task_end() if it is still asked to end. False, changing
 * nothing, if a bg_task_resume() took that back: go on. */
bool bg_task_end_if_stopping(struct bg_task *bg);

#endif /* BG_TASK_H */
