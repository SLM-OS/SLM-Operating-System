/*
 * session_reap.c - see session_reap.h.
 */

#include "session_reap.h"

#include "kill_defer.h"
#include "sched.h"
#include "smp.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static DEFINE_SPINLOCK(reap_lock);  /* everything here */
static struct session_reap *watch_head;
static struct session_reap *reap_head;
/* What the release task works on, until session_reap_done(). */
static struct session_reap *reap_current;
static bool reap_running;           /* a release task exists: reap_self's */
static struct session_reap reap_self;
static uint64_t reap_retry_at;      /* no new task before this; 0 = any time */

static void post_locked(struct session_reap *node)
{
    node->next = reap_head;
    __atomic_store_n(&reap_head, node, __ATOMIC_RELEASE);
}

void session_reap_post(struct session_reap *node)
{
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    post_locked(node);
    spin_unlock_irqrestore(&reap_lock, flags);
}

void session_reap_done(void)
{
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    reap_current = NULL;
    spin_unlock_irqrestore(&reap_lock, flags);
}

/* ---------- Watched tasks ---------- */

/* Take the watch `seq` off the list, or return NULL: it is over. */
static struct session_reap *unwatch_locked(uintptr_t seq)
{
    for (struct session_reap **p = &watch_head; *p != NULL; p = &(*p)->watch_next) {
        struct session_reap *node = *p;
        if (node->seq == seq) {
            __atomic_store_n(p, node->watch_next, __ATOMIC_RELEASE);
            node->watch_next = NULL;
            return node;
        }
    }
    return NULL;
}

/* The task of the watch `arg` is gone. Its cleanup callback, and called by
 * session_reap_poll(). A number and not the node: the callback can come so
 * late that the poll was faster and the node watches another task. */
static void watched_task_gone(void *arg)
{
    irq_flags_t irq = irq_save();   /* taken off and acted on: no kill between */
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    struct session_reap *node = unwatch_locked((uintptr_t)arg);
    spin_unlock_irqrestore(&reap_lock, flags);
    if (node != NULL) {
        node->killed(node);
    }
    irq_restore(irq);
}

void session_reap_watch(struct session_reap *node, struct task *task,
                        void (*killed)(struct session_reap *node))
{
    static uintptr_t last_seq;
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    node->seq = ++last_seq;
    node->killed = killed;
    node->task = task;
    node->generation = task->generation;
    node->over_since = 0;
    node->watch_next = watch_head;
    task_set_cleanup(task, watched_task_gone, (void *)node->seq);
    __atomic_store_n(&watch_head, node, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&reap_lock, flags);
}

void session_reap_unwatch(struct session_reap *node)
{
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    (void)unwatch_locked(node->seq);
    spin_unlock_irqrestore(&reap_lock, flags);
}

/* A watched task that is gone although its cleanup callback has not run: whoever
 * reclaimed its slot, or was about to, was killed on the way. A slot that is
 * still there gets a second for its owner to reclaim it. */
static bool watch_check_one(void)
{
    struct task *reclaim = NULL;
    uint32_t generation = 0;
    uintptr_t gone = 0;
    const uint64_t now = timer_get_count();
    irq_flags_t irq = irq_save();
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    for (struct session_reap *n = watch_head; n != NULL; n = n->watch_next) {
        if (!task_is_over(n->task, n->generation)) {
            continue;
        }
        if (__atomic_load_n(&n->task->generation, __ATOMIC_ACQUIRE) != n->generation) {
            gone = n->seq;
            break;
        }
        if (n->over_since == 0) {
            n->over_since = now;
        } else if (now - n->over_since >= timer_get_frequency()) {
            n->over_since = now;    /* if it is refused */
            reclaim = n->task;
            generation = n->generation;
            break;
        }
    }
    spin_unlock_irqrestore(&reap_lock, flags);
    if (gone != 0) {
        watched_task_gone((void *)gone);
    } else if (reclaim != NULL) {
        (void)task_destroy_gen(reclaim, generation);    /* runs the callback */
    }
    irq_restore(irq);
    return gone != 0 || reclaim != NULL;
}

/* ---------- The release task ---------- */

irq_flags_t session_reap_cpu0_irqsave(void)
{
    for (;;) {
        irq_flags_t flags = irq_save();
        if (cpu_id() == 0) {
            return flags;
        }
        irq_restore(flags);
        task_set_affinity(task_current(), 0);
        task_sleep_ms(1);           /* it wakes on the CPU it is pinned to */
    }
}

/* It was killed; what it had not finished goes back on the list. */
static void reap_task_killed(struct session_reap *self)
{
    (void)self;
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    reap_running = false;
    if (reap_current != NULL) {
        post_locked(reap_current);
        reap_current = NULL;
    }
    spin_unlock_irqrestore(&reap_lock, flags);
}

static void reap_task(void *arg)
{
    (void)arg;
    for (;;) {
        /* A kill of this task waits until the node it took is released, or
         * stops it by force: see reap_task_killed(). */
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
        } else {
            (void)unwatch_locked(reap_self.seq);
            reap_running = false;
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

static void start_reap_task(void)
{
    /* IRQs stay masked from the mark to the hand-over, so a kill of the
     * calling task cannot leave the mark without a task. One task creation
     * long, as in the accept callbacks. */
    irq_flags_t irq = irq_save();
    const uint64_t now = timer_get_count();
    irq_flags_t flags = spin_lock_irqsave(&reap_lock);
    const bool start = reap_head != NULL && !reap_running &&
                       (reap_retry_at == 0 || now >= reap_retry_at);
    if (start) {
        reap_running = true;
        reap_retry_at = 0;
    }
    spin_unlock_irqrestore(&reap_lock, flags);
    if (start) {
        struct task *t = task_create_with_priority("sess-reap", reap_task, NULL,
                                                   TASK_PRIORITY_NORMAL);
        if (t == NULL) {
            /* No task slot or no memory: try again in a second. */
            flags = spin_lock_irqsave(&reap_lock);
            reap_running = false;
            reap_retry_at = now + timer_get_frequency();
            spin_unlock_irqrestore(&reap_lock, flags);
        } else {
            session_reap_watch(&reap_self, t, reap_task_killed);
            task_set_affinity(t, 0);
            scheduler_add_task(t);
        }
    }
    irq_restore(irq);
}

void session_reap_poll(void)
{
    while (__atomic_load_n(&watch_head, __ATOMIC_ACQUIRE) != NULL && watch_check_one()) {
    }
    if (__atomic_load_n(&reap_head, __ATOMIC_ACQUIRE) != NULL) {
        start_reap_task();
    }
}
