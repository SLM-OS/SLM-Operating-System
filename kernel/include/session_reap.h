/*
 * session_reap.h - release what a killed session task held (#1802, #1578).
 *
 * A killed task runs none of its own code again. What it owned is released
 * from its cleanup callback (task_set_cleanup), which can run inside
 * schedule() on any CPU: it must not sleep, and it must not call lwIP, which
 * belongs to CPU 0. Closing an upload's file sleeps (LittleFS takes a
 * mutex), and closing a connection is an lwIP call. So the callback only
 * posts a node here, and a short-lived task on CPU 0 does the release.
 *
 * That task exists only while there is something to release. net_poll()
 * starts it, and so does the end of a `kill`, which covers builds and boots
 * without a network.
 */

#ifndef SESSION_REAP_H
#define SESSION_REAP_H

struct session_reap {
    struct session_reap *next;
    /* Runs on CPU 0, in task context, inside a kill-deferred section. May
     * sleep. Ends with session_reap_done(). If the release task is killed by
     * force before that, a new one calls this again, so each step must allow
     * a second run. */
    void (*release)(struct session_reap *node);
};

/* release() has done everything. Call it in one IRQs-off step with giving
 * away the memory the node is in, or with the last thing that must not be
 * done twice. */
void session_reap_done(void);

/* Queue `node`, which must not be queued already. Any context; never sleeps. */
void session_reap_post(struct session_reap *node);

/* Start the release task if something is queued and none runs. Cheap when the
 * queue is empty. Task context. */
void session_reap_poll(void);

#endif /* SESSION_REAP_H */
