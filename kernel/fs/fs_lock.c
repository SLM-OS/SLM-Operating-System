/*
 * fs_lock.c - the sleeping lock of the file system code (#1594)
 */

#include "../include/fs_lock.h"

#include "../include/arch.h"
#include "../include/debug.h"
#include "../include/lockdep.h"
#include "../include/smp.h"
#include "../include/task.h"
#include "../include/timer.h"

static uint32_t g_bad_callers;

static void check_context(const void *caller)
{
    if (!arch_irqs_enabled() && task_entry_unmasks_irq(cpu_id())) {
        if (__atomic_fetch_add(&g_bad_callers, 1, __ATOMIC_RELAXED) == 0) {
            WARN("file system called with interrupts off, from %p",
                 caller);
        }
    }
    LOCKDEP_MIGHT_SLEEP("fs_lock");
}

void fs_lock(pi_mutex_t *lock)
{
    if (!task_current()) {          /* kernel_main() before any task: fs_lock.h */
        return;
    }
    check_context(__builtin_return_address(0));
    pi_mutex_lock(lock);
}

bool fs_lock_timeout(pi_mutex_t *lock, uint32_t wait_ms)
{
    if (!task_current()) {
        return true;
    }
    check_context(__builtin_return_address(0));
    const uint64_t start = timer_get_count();
    const uint64_t limit = (uint64_t)wait_ms * timer_get_frequency() / 1000u;
    while (!pi_mutex_trylock(lock)) {
        if (timer_get_count() - start >= limit) {
            return false;
        }
        task_sleep_ms(10);
    }
    return true;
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
