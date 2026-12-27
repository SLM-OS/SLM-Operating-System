/*
 * session_reap.c - see session_reap.h.
 */

#include "session_reap.h"

#include "kill_defer.h"
#include "sched.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static DEFINE_SPINLOCK(reap_lock);
static struct session_reap *reap_head;
/* What the release task works on, until session_reap_done(). */
static struct session_reap *reap_current;
/* Which release task runs, 0 for none. A number rather than a flag: the
 * cleanup callback of a task that ended long ago must not clear the mark of
 * the one that runs now. */
static uintptr_t reap_running;
static uintptr_t reap_seq;
static uint64_t reap_retry_at;      /* no new task before this; 0 = any time */

void session_reap_post(struct session_reap *node)
{
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    node->next = reap_head;
    __atomic_store_n(&reap_head, node, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&reap_lock, flags);
}

void session_reap_done(void)
{
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    reap_current = NULL;
    spin_unlock_irqrestore(&reap_lock, flags);
}

/* The release task is gone. Only a killed one still has the mark; what it had
 * not finished goes back on the list. */
static void reap_task_gone(void *arg)
{
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    if (reap_running == (uintptr_t)arg) {
        reap_running = 0;
        if (reap_current != NULL) {
            reap_current->next = reap_head;
            __atomic_store_n(&reap_head, reap_current, __ATOMIC_RELEASE);
            reap_current = NULL;
        }
    }
    spin_unlock_irqrestore(&reap_lock, flags);
}

static void reap_task(void *arg)
{
    for (;;) {
        /* A kill of this task waits until the node it took is released, or
         * stops it by force: see reap_task_gone(). */
        if (!kill_defer_enter()) {
            task_sleep_ms(1);
            continue;
        }
        irq_flags_t flags = spin_lock_irqsave(&reap_lock);
        struct session_reap *node = reap_head;
        if (node != NULL) {
            __atomic_store_n(&reap_head, node->next, __ATOMIC_RELEASE);
            node->next = NULL;
            reap_current = node;
        } else if (reap_running == (uintptr_t)arg) {
            reap_running = 0;
        }
        spin_unlock_irqrestore(&reap_lock, flags);
        if (node != NULL) {
            node->release(node);
        }
        kill_defer_exit();
        if (node == NULL) {
            break;
        }
    }
    task_exit();
}

void session_reap_poll(void)
{
    if (__atomic_load_n(&reap_head, __ATOMIC_ACQUIRE) == NULL) {
        return;
    }
    /* IRQs stay masked from the mark to the hand-over, so a kill of the
     * calling task cannot leave the mark without a task. One task creation
     * long, as in the accept callbacks. */
    irq_flags_t irq = irq_save();
    const uint64_t now = timer_get_count();
    uintptr_t mine = 0;
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    if (reap_head != NULL && reap_running == 0 &&
        (reap_retry_at == 0 || now >= reap_retry_at)) {
        reap_seq = (reap_seq == UINTPTR_MAX) ? 1 : reap_seq + 1;
        mine = reap_seq;
        reap_running = mine;
        reap_retry_at = 0;
    }
    spin_unlock_irqrestore(&reap_lock, flags);
    if (mine != 0) {
        struct task *t = task_create_with_priority("sess-reap", reap_task,
                                                   (void *)mine,
                                                   TASK_PRIORITY_NORMAL);
        if (t == NULL) {
            /* No task slot or no memory: try again in a second. */
            flags = spin_lock_irqsave(&reap_lock);
            reap_running = 0;
            reap_retry_at = now + timer_get_frequency();
            spin_unlock_irqrestore(&reap_lock, flags);
        } else {
            task_set_cleanup(t, reap_task_gone, (void *)mine);
            task_set_affinity(t, 0);
            scheduler_add_task(t);
        }
    }
    irq_restore(irq);
}
