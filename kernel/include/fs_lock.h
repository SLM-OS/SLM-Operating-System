/*
 * fs_lock.h - the sleeping lock of the file system code (#1594)
 *
 * A pi_mutex: its holder can be preempted, and a task that waits for it
 * sleeps, so card I/O under it costs no interrupts-off time on any CPU. A task
 * that holds it cannot be killed (task_kill refuses), and a killed waiter
 * leaves the queue.
 *
 * Without a current task the lock is skipped. That is the boot code in
 * kernel_main(): there is nothing to block, and no second user as long as
 * kernel_main() makes no file system call after its first scheduler_add_task().
 *
 * Callers must be able to sleep: no spinlock held, interrupts on. Not from an
 * interrupt handler, and not from an lwIP callback.
 */
#ifndef FS_LOCK_H
#define FS_LOCK_H

#include <stdbool.h>
#include <stdint.h>
#include "pi_mutex.h"

void fs_lock(pi_mutex_t *lock);
void fs_unlock(pi_mutex_t *lock);

/* False when the lock is still taken after wait_ms. It tries every 10 ms: it does
 * not queue and does not raise the holder's priority, and waiting fs_lock()
 * callers go first. So under steady load from several tasks it can fail though
 * no operation hangs. Callers must treat that as "not done" (sync and reboot
 * refuse and change nothing). */
bool fs_lock_timeout(pi_mutex_t *lock, uint32_t wait_ms);

/* Calls of fs_lock() made with interrupts off on a CPU where tasks run with
 * them on: each is a caller that breaks the rule above. */
uint32_t fs_lock_bad_callers(void);

#endif /* FS_LOCK_H */
