/*
 * bg_task.c - one background task at a time, released on a kill too (#1871).
 * See bg_task.h.
 */

#include "bg_task.h"

#include "kill_defer.h"
#include "sched.h"
#include "spinlock.h"
#include <stddef.h>

static bool bg_move(struct bg_task *bg, uint32_t from, uint32_t to)
{
    return __atomic_compare_exchange_n(&bg->state, &from, to, false, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}

/* The task's cleanup callback: runs in task_destroy(), once the task is off
 * its CPU. Not for a task that ended through bg_task_end(), which disarms it:
 * by then the state may belong to the next task. */
static void bg_task_cleanup(void *arg)
{
    struct bg_task *bg = arg;
    __atomic_store_n(&bg->state, BG_IDLE, __ATOMIC_RELEASE);
}

static int bg_task_launch_claimed(struct bg_task *bg, const char *name, task_entry_t entry,
                                  void *arg, uint32_t cpu, void (*prepare)(void))
{
    if (prepare) {
        prepare();
    }
    struct task *t = task_create(name, entry, arg);
    if (!t) {
        __atomic_store_n(&bg->state, BG_IDLE, __ATOMIC_RELEASE);
        return BG_NO_TASK;
    }
    task_set_cleanup(t, bg_task_cleanup, bg);
    t->cpu_affinity = cpu;
    /* Before the add: the task may run and end before the add returns. Fails
     * if a stop came already; the task then sees it. */
    (void)bg_move(bg, BG_STARTING, BG_RUNNING);
    if (scheduler_add_task_to_cpu(t, cpu) != 0) {
        scheduler_terminate_task(t);
        task_destroy(t);                /* runs the cleanup */
        return BG_NO_CPU;
    }
    return BG_OK;
}

int bg_task_launch(struct bg_task *bg, const char *name, task_entry_t entry, void *arg,
                   uint32_t cpu, void (*prepare)(void))
{
    /* A kill of the caller waits until the state has an owner that can
     * release it: the new task, or nobody. */
    if (!kill_defer_enter_unforced()) {
        return BG_BUSY;
    }
    int rc = BG_BUSY;
    if (bg_move(bg, BG_IDLE, BG_STARTING)) {
        rc = bg_task_launch_claimed(bg, name, entry, arg, cpu, prepare);
    }
    kill_defer_exit_unforced();
    return rc;
}

void bg_task_stop(struct bg_task *bg)
{
    /* Until the state is one that a stop does not change. */
    while (!bg_move(bg, BG_RUNNING, BG_STOPPING) && !bg_move(bg, BG_STARTING, BG_STOPPING)) {
        uint32_t s = __atomic_load_n(&bg->state, __ATOMIC_ACQUIRE);
        if (s == BG_IDLE || s == BG_STOPPING) {
            return;
        }
    }
}

bool bg_task_resume(struct bg_task *bg)
{
    return bg_move(bg, BG_STOPPING, BG_RUNNING) || bg_task_active(bg);
}

bool bg_task_active(const struct bg_task *bg)
{
    return __atomic_load_n(&bg->state, __ATOMIC_ACQUIRE) != BG_IDLE;
}

bool bg_task_stopping(const struct bg_task *bg)
{
    return __atomic_load_n(&bg->state, __ATOMIC_ACQUIRE) == BG_STOPPING;
}

/* Both ends disarm the cleanup and release in one step for a kill: a killed
 * task runs on until its next schedule(), which cannot come while IRQs are
 * masked, and task_destroy() reads the callback only after that. */
void bg_task_end(struct bg_task *bg)
{
    irq_flags_t flags = irq_save();
    task_set_cleanup(task_current(), NULL, NULL);
    __atomic_store_n(&bg->state, BG_IDLE, __ATOMIC_RELEASE);
    irq_restore(flags);
}

bool bg_task_end_if_stopping(struct bg_task *bg)
{
    irq_flags_t flags = irq_save();
    bool ended = bg_move(bg, BG_STOPPING, BG_IDLE);
    if (ended) {
        task_set_cleanup(task_current(), NULL, NULL);
    }
    irq_restore(flags);
    return ended;
}
