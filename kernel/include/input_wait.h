/*
 * input_wait.h - pause between polls of a shell input source (#1543)
 *
 * Shell input is polled: the Jetson console reads a mailbox, the QEMU ARM64
 * console and the x86-64 console in a virtual machine read an emulated UART,
 * a telnet session reads the ring that net_pump fills. (The Pi 5 console and
 * x86-64 hardware do not use this pause.) Polling with a bare yield()
 * finds data within microseconds but never lets the CPU idle. Always
 * sleeping costs up to two ticks at every empty poll, which made `xput-bin`
 * uploads slow (#597).
 *
 * input_wait_pause() does both: it yields for the first
 * INPUT_WAIT_GRACE_MS of a wait and sleeps INPUT_WAIT_SLEEP_MS at a time
 * after that. The time runs from the start of the wait, not from the last
 * byte: a reader that spent 50 ms writing a block to flash still gets the
 * whole grace when it comes back for the next one.
 *
 * Latency seen by a byte that arrives while the reader waits, in ticks of
 * TIME_SLICE_MS (10 ms), plus the time other ready tasks hold the CPU:
 *   - within the grace: the next yield() round;
 *   - after it: until the current sleep ends. A sleep ends at the first
 *     tick after INPUT_WAIT_SLEEP_MS. The first sleep starts anywhere in a
 *     tick, so it can last INPUT_WAIT_SLEEP_MS plus one tick (18 ms). Each
 *     later one starts at a tick and ends by the next (10 ms).
 *
 * No pointer to the waiting task is stored and nobody wakes it early, so
 * nothing here points at a task that task_kill() has stopped. The pause does
 * not touch task::input_wait (#1047) either: that mark belongs to the
 * console's callers of uart_getc(). A sleeping reader is not the current
 * task, so ticks during its sleep count as idle without a mark.
 */

#ifndef INPUT_WAIT_H
#define INPUT_WAIT_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"

/* Two ticks: longer than net_pump's 10 ms back-off sleep, so the grace
 * normally outlasts one empty pump pass during an upload, and long against
 * the 87 us per byte of a line pasted at 115200 baud. A choice, not a
 * measured optimum. */
#define INPUT_WAIT_GRACE_MS 20u

/* Just under a tick. A sleep that starts right after a tick then ends at
 * the next tick of this CPU. With 1 ms it would end at the first tick of any
 * CPU (every CPU's tick wakes expired sleepers), up to once per CPU per
 * tick; with a whole tick it would skip to the tick after next. */
#define INPUT_WAIT_SLEEP_MS (TIME_SLICE_MS - 2u)

/* One wait for input. Initialise with INPUT_WAIT_INIT before the first
 * poll; use a new one for each wait. */
struct input_wait {
    uint64_t start;     /* timer_get_count() at the first pause */
    bool     started;
};
#define INPUT_WAIT_INIT { 0, false }

/* True while a wait that began at `start` should keep yielding. Counts are
 * timer_get_count() values, `freq` is timer_get_frequency(). A frequency of
 * 0 (timer not set up, so task_sleep_ms() would return at once) counts as
 * inside the grace. */
bool input_wait_in_grace(uint64_t now, uint64_t start, uint64_t freq,
                         uint32_t grace_ms);

/* Called after a poll found nothing: yield or sleep, then return so that
 * the caller polls again. Yields when no task runs yet (early boot). Task
 * context, no spinlock held, like yield(). */
void input_wait_pause(struct input_wait *w);

/* Wait, pausing as above, until `*reg & mask` is non-zero; returns the value
 * read. `reg` is read once per poll and never written. The whole wait of the
 * Jetson console: uart_getc() (uart_tegra.c) calls it on the TCU mailbox, and
 * test_input_wait.c on a variable. */
uint32_t input_wait_reg(const volatile uint32_t *reg, uint32_t mask);

#endif /* INPUT_WAIT_H */
