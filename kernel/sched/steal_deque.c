/*
 * steal_deque.c - Bounded deque for per-CPU work-stealing run queues
 *
 * Issue #59, Phase A. See kernel/include/steal_deque.h for semantics.
 *
 * Implementation notes:
 *   - Indices grow monotonically (no wraparound reset). The modulo
 *     STEAL_DEQUE_CAPACITY happens only at array access time. This is
 *     lifted straight from the Chase-Lev paper — it makes owner/thief
 *     races straightforward to reason about in a future lock-free port.
 *   - Capacity MUST be a power of two; the mask (`CAP - 1`) avoids a
 *     divide instruction.
 *   - All entry points are **lockless internally** — the caller is
 *     responsible for serializing access. sched.c holds
 *     `steal_deque_lock[cpu]` (cacheable) across every push / pop /
 *     steal / remove. (An embedded spinlock was once neutered by
 *     SPINLOCK_SKIP_LOCKING on Jetson, #166.)
 */

#include "steal_deque.h"
#include "task.h"

#include <stdint.h>

/* Power of two and >= MAX_TASKS: asserted next to the #define
 * (steal_deque.h), so every includer sees the constraint. */

#define DEQUE_MASK (STEAL_DEQUE_CAPACITY - 1)

void steal_deque_init(steal_deque_t *d)
{
    d->bottom = 0;
    d->top = 0;
    for (uint32_t i = 0; i < STEAL_DEQUE_CAPACITY; i++) {
        d->buf[i] = (struct task *)0;
        d->gen_buf[i] = 0;
    }
}

/*
 * Squeeze the NULL slots out of [top, bottom), keeping the order of the
 * remaining entries and `bottom`; `top` moves up by the number of NULLs.
 * Walks from bottom-1 down: the write index w never drops below the read
 * index r, so no entry is overwritten before it is read. O(capacity),
 * only on a push that finds the range full.
 */
static void steal_deque_compact(steal_deque_t *d)
{
    uint32_t w = d->bottom;
    for (uint32_t r = d->bottom; r != d->top; ) {
        r--;
        struct task *t = d->buf[r & DEQUE_MASK];
        if (t) {
            w--;
            if (w != r) {
                d->buf[w & DEQUE_MASK] = t;
                d->gen_buf[w & DEQUE_MASK] = d->gen_buf[r & DEQUE_MASK];
            }
        }
    }
    for (uint32_t i = d->top; i != w; i++) {
        d->buf[i & DEQUE_MASK] = (struct task *)0;
        d->gen_buf[i & DEQUE_MASK] = 0;
    }
    d->top = w;
}

int steal_deque_push(steal_deque_t *d, struct task *t)
{
    /* One entry per task pointer (#1210). Without this a task woken
     * repeatedly on a CPU no thief probes left one entry per wake (the
     * owner never pops), and 32 wakes filled the deque. Refreshing the
     * generation keeps the entry valid for t's current life: an entry
     * captured in an earlier life of this task_table slot (#139) is
     * replaced, not left beside the new one. */
    for (uint32_t i = d->top; i != d->bottom; i++) {
        if (d->buf[i & DEQUE_MASK] == t) {
            d->gen_buf[i & DEQUE_MASK] = t->generation;
            return 0;
        }
    }

    /* `bottom - top` is unsigned subtraction; wraps cleanly modulo 2^32
     * as long as the logical invariant `bottom >= top` holds (which the
     * external lock guarantees on every call). After roughly 2^32 push
     * cycles on the same deque the absolute counters wrap, but the
     * difference still computes the correct live count modulo 2^32 —
     * the capacity check is a `>=` against a small bound, so the
     * wrap is benign. At a realistic per-CPU push rate (single-digit
     * thousands per second under heavy spawn churn), reaching 2^32
     * would take decades; flagged here only so a future maintainer
     * who widens these to int64 doesn't think this is broken. */
    uint32_t size = d->bottom - d->top;
    if (size >= STEAL_DEQUE_CAPACITY) {
        /* Full of index range, perhaps not of tasks: drop the NULL slots
         * steal_deque_remove left (terminated tasks), then re-check. */
        steal_deque_compact(d);
        size = d->bottom - d->top;
        if (size >= STEAL_DEQUE_CAPACITY) {
            return -1;
        }
    }

    uint32_t idx = d->bottom & DEQUE_MASK;
    d->buf[idx] = t;
    /* Capture the task's current generation (#139). The task pointer
     * this slot holds is this-task's-life-number `t->generation` —
     * any later task_destroy + recycle will bump `t->generation` so
     * the still-in-deque entry becomes distinguishable as stale. */
    d->gen_buf[idx] = t->generation;
    d->bottom++;

    return 0;
}

struct task *steal_deque_pop(steal_deque_t *d, uint32_t *out_gen)
{
    /* Skip NULL slots left behind by `steal_deque_remove` — those were
     * live entries at push time but the task has been terminated or
     * recycled. Not advancing past them would let the caller see a
     * NULL and mistake the deque for empty, while actual live tasks
     * sit deeper in the live range. */
    while (d->bottom != d->top) {
        d->bottom--;
        uint32_t idx = d->bottom & DEQUE_MASK;
        struct task *t = d->buf[idx];
        uint32_t gen = d->gen_buf[idx];
        d->buf[idx] = (struct task *)0;
        d->gen_buf[idx] = 0;
        if (t) {
            if (out_gen) *out_gen = gen;
            return t;
        }
    }

    return (struct task *)0;
}

struct task *steal_deque_steal(steal_deque_t *d, uint32_t *out_gen)
{
    /* Same NULL-skip as pop. Bounded by (bottom - top) probes. */
    while (d->top != d->bottom) {
        uint32_t idx = d->top & DEQUE_MASK;
        struct task *t = d->buf[idx];
        uint32_t gen = d->gen_buf[idx];
        d->buf[idx] = (struct task *)0;
        d->gen_buf[idx] = 0;
        d->top++;
        if (t) {
            if (out_gen) *out_gen = gen;
            return t;
        }
    }

    return (struct task *)0;
}

uint32_t steal_deque_size(const steal_deque_t *d)
{
    return d->bottom - d->top;
}

int steal_deque_is_empty(const steal_deque_t *d)
{
    return d->bottom == d->top;
}

int steal_deque_remove(steal_deque_t *d, struct task *t)
{
    if (t == (struct task *)0) {
        return 0;
    }

    int cleared = 0;
    /* Walk the live range [top, bottom). Monotonic indices; mask at
     * access time. A matching slot is cleared to NULL in-place rather
     * than compacted — the steal and pop paths skip NULL slots, so
     * leaving a gap costs one extra probe at steal time but avoids
     * moving elements (which would require updating both top and
     * bottom atomically).
     *
     * Exit on first match: a task pointer appears at most once, because
     * steal_deque_push refreshes an existing entry instead of adding a
     * second one (#1210). */
    for (uint32_t i = d->top; i != d->bottom; i++) {
        if (d->buf[i & DEQUE_MASK] == t) {
            d->buf[i & DEQUE_MASK] = (struct task *)0;
            d->gen_buf[i & DEQUE_MASK] = 0;
            cleared = 1;
            break;
        }
    }

    return cleared;
}
