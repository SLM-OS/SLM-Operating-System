/*
 * input_wait.c - pause between polls of a shell input source (#1543).
 * See input_wait.h for the rule and its latency.
 */

#include "input_wait.h"
#include "sched.h"
#include "task.h"
#include "timer.h"

bool input_wait_in_grace(uint64_t now, uint64_t start, uint64_t freq,
                         uint32_t grace_ms)
{
    if (freq == 0) {
        return true;
    }
    /* Compared in counts, so a wait of any length cannot overflow. */
    return now - start < (uint64_t)grace_ms * freq / 1000u;
}

void input_wait_pause(struct input_wait *w)
{
    uint64_t now = timer_get_count();
    if (!w->started) {
        w->started = true;
        w->start = now;
    }
    if (task_current() == NULL ||
        input_wait_in_grace(now, w->start, timer_get_frequency(),
                            INPUT_WAIT_GRACE_MS)) {
        yield();
        return;
    }
    /* task_sleep_ms, not sleep_ms: on x86-64 sleep_ms is a yield loop. */
    task_sleep_ms(INPUT_WAIT_SLEEP_MS);
}

uint32_t input_wait_reg(const volatile uint32_t *reg, uint32_t mask)
{
    struct input_wait wait = INPUT_WAIT_INIT;
    for (;;) {
        uint32_t val = *reg;
        if (val & mask) {
            return val;
        }
        input_wait_pause(&wait);
    }
}
