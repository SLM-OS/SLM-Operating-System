/*
 * session_reap.h - release what a killed session task held (#1802, #1578).
 *
 * A killed task runs none of its own code again. That it is gone is noticed
 * in its cleanup callback, which can run inside schedule() on any CPU: it must
 * not sleep, and it must not call lwIP, which belongs to CPU 0. Closing an
 * upload's file sleeps (LittleFS takes a mutex), and closing a connection is
 * an lwIP call. So killed() only posts a node here, and a short-lived task on
 * CPU 0 does the release.
 *
 * The callback alone is not enough: it runs in whichever task reclaims the
 * dead one's slot, and is lost if that task is itself killed on the way. So
 * session_reap_poll() looks after the watched tasks too.
 *
 * net_poll() polls, and so does the end of a `kill`, which covers builds and
 * boots without a network.
 */

#ifndef SESSION_REAP_H
#define SESSION_REAP_H

#include <stdint.h>

#include "spinlock.h"

struct task;

struct session_reap {
    struct session_reap *next;
    /* Runs in the release task, inside a kill-deferred section. May
     * sleep. Ends with session_reap_done(). If the release task is killed by
     * force before that, a new one calls this again, so each step must allow
     * a second run. */
    void (*release)(struct session_reap *node);

    /* session_reap_watch()'s. */
    struct session_reap *watch_next;
    void (*killed)(struct session_reap *node);
    struct task *task;
    uint32_t generation;
    uintptr_t seq;
    uint64_t over_since;
};

/* Call killed(node) once if `task` ends in any way before
 * session_reap_unwatch(node): with IRQs masked, on any CPU, no lock held. Uses
 * the task's cleanup callback. Before scheduler_add_task(task). */
void session_reap_watch(struct session_reap *node, struct task *task,
                        void (*killed)(struct session_reap *node));

/* The watched task ends by itself and has released everything. For that task,
 * in one IRQs-off step with giving away the memory the node is in. */
void session_reap_unwatch(struct session_reap *node);

/* For release(), before it calls lwIP: masks IRQs with the release task on
 * CPU 0, where it goes back first if someone has pinned it elsewhere. May
 * sleep. Undo with irq_restore(). */
irq_flags_t session_reap_cpu0_irqsave(void);

/* release() has done everything. Call it in one IRQs-off step with giving
 * away the memory the node is in, or with the last thing that must not be
 * done twice. */
void session_reap_done(void);

/* Queue `node`, which must not be queued already. Any context; never sleeps. */
void session_reap_post(struct session_reap *node);

/* Notice watched tasks that are gone, and start the release task if something
 * is queued and none runs. Cheap when there is nothing to do. Task context. */
void session_reap_poll(void);

#endif /* SESSION_REAP_H */
