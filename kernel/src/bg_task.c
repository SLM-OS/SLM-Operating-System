/*
 * bg_task.c - one background task at a time, released on a kill too (#1871).
 * See bg_task.h.
 *
 * The word is the state and the token of the task it belongs to
 * (kill_defer_task_token(): slot + 1 in the low half, generation in the high
 * one), so both change in one compare-and-swap. A word whose task is gone
 * counts as BG_IDLE, wherever it is read: nothing has to run for a killed
 * task, and a kill that is itself cut short loses nothing.
 */

#include "bg_task.h"

#include "kill_defer.h"
#include "sched.h"
#include <stddef.h>

#define BG_STATE_BITS   2u
#define BG_STATE_MASK   ((1u << BG_STATE_BITS) - 1u)

static uint64_t bg_make(uint64_t owner, enum bg_state state)
{
    return (owner & 0xffffffff00000000u) | (uint32_t)owner << BG_STATE_BITS | (uint32_t)state;
}

static uint64_t bg_owner(uint64_t w)
{
    return (w & 0xffffffff00000000u) | (uint32_t)w >> BG_STATE_BITS;
}

static bool bg_swap(struct bg_task *bg, uint64_t *seen, uint64_t to)
{
    return __atomic_compare_exchange_n(&bg->word, seen, to, false, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}

/* The state of `bg`; `w` gets the word it was read from. */
static enum bg_state bg_read(const struct bg_task *bg, uint64_t *w)
{
    *w = __atomic_load_n(&bg->word, __ATOMIC_ACQUIRE);
    return kill_defer_task_gone(bg_owner(*w)) ? BG_IDLE : (enum bg_state)(*w & BG_STATE_MASK);
}

static int bg_task_launch_claimed(struct bg_task *bg, const char *name, task_entry_t entry,
                                  void *arg, uint32_t cpu, void (*prepare)(void))
{
    if (prepare) {
        prepare();
    }
    struct task *t = task_create(name, entry, arg);
    if (!t) {
        __atomic_store_n(&bg->word, 0u, __ATOMIC_RELEASE);
        return BG_NO_TASK;
    }
    t->cpu_affinity = cpu;
    /* The state goes to the task before the add: it may run and end before
     * the add returns. A stop that came already stays. */
    uint64_t w;
    enum bg_state s;
    do {
        s = bg_read(bg, &w);
    } while (!bg_swap(bg, &w, bg_make(kill_defer_token_of(t),
                                      s == BG_STARTING ? BG_RUNNING : s)));
    if (scheduler_add_task_to_cpu(t, cpu) != 0) {
        __atomic_store_n(&bg->word, 0u, __ATOMIC_RELEASE);
        scheduler_terminate_task(t);
        task_destroy(t);
        return BG_NO_CPU;
    }
    return BG_OK;
}

int bg_task_launch(struct bg_task *bg, const char *name, task_entry_t entry, void *arg,
                   uint32_t cpu, void (*prepare)(void))
{
    /* A kill of the caller waits, or it could leave a task that was created
     * and never queued. */
    if (!kill_defer_enter_unforced()) {
        return BG_BUSY;
    }
    int rc = BG_BUSY;
    uint64_t w;
    while (bg_read(bg, &w) == BG_IDLE) {
        if (bg_swap(bg, &w, bg_make(kill_defer_task_token(), BG_STARTING))) {
            rc = bg_task_launch_claimed(bg, name, entry, arg, cpu, prepare);
            break;
        }
        /* Another launch, or a late bg_task_stop() of a task that is gone:
         * only the first one is a reason to refuse. */
    }
    kill_defer_exit_unforced();
    return rc;
}

void bg_task_stop(struct bg_task *bg)
{
    uint64_t w;
    enum bg_state s;
    do {
        s = bg_read(bg, &w);
        if (s == BG_IDLE || s == BG_STOPPING) {
            return;
        }
    } while (!bg_swap(bg, &w, bg_make(bg_owner(w), BG_STOPPING)));
}

bool bg_task_resume(struct bg_task *bg)
{
    uint64_t w;
    enum bg_state s;
    do {
        s = bg_read(bg, &w);
        if (s != BG_STOPPING) {
            return s != BG_IDLE;
        }
    } while (!bg_swap(bg, &w, bg_make(bg_owner(w), BG_RUNNING)));
    return true;
}

bool bg_task_active(const struct bg_task *bg)
{
    uint64_t w;
    return bg_read(bg, &w) != BG_IDLE;
}

bool bg_task_stopping(const struct bg_task *bg)
{
    uint64_t w;
    return bg_read(bg, &w) == BG_STOPPING;
}

/* The word is the calling task's: no other launch takes it before this. */
void bg_task_end(struct bg_task *bg)
{
    __atomic_store_n(&bg->word, 0u, __ATOMIC_RELEASE);
}

bool bg_task_end_if_stopping(struct bg_task *bg)
{
    uint64_t w;
    return bg_read(bg, &w) == BG_STOPPING && bg_swap(bg, &w, 0u);
}
