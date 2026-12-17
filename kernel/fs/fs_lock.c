/*
 * fs_lock.c - the sleeping lock of the file system code (#1594)
 */

#include "../include/fs_lock.h"

#include "../include/arch.h"
#include "../include/debug.h"
#include "../include/lockdep.h"
#include "../include/smp.h"
#include "../include/task.h"

static uint32_t g_bad_callers;

void fs_lock(pi_mutex_t *lock)
{
    if (!task_current()) {
        return;
    }
    if (!arch_irqs_enabled() && task_entry_unmasks_irq(cpu_id())) {
        if (__atomic_fetch_add(&g_bad_callers, 1, __ATOMIC_RELAXED) == 0) {
            WARN("file system called with interrupts off, from %p",
                 __builtin_return_address(0));
        }
    }
    LOCKDEP_MIGHT_SLEEP("fs_lock");
    pi_mutex_lock(lock);
}

void fs_unlock(pi_mutex_t *lock)
{
    if (task_current()) {
        pi_mutex_unlock(lock);
    }
}

uint32_t fs_lock_bad_callers(void)
{
    return __atomic_load_n(&g_bad_callers, __ATOMIC_RELAXED);
}
