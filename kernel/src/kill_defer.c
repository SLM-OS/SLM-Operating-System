/*
 * kill_defer.c — sections a kill waits for (#1636). See kill_defer.h.
 *
 * One 64-bit word per task slot: the generation of the task it describes in
 * the high half, KD_IN (inside a section) and KD_REQ (a kill is requested)
 * in the low bits. A word whose generation is not the slot's current one
 * belongs to an earlier occupant and means nothing. Both sides change the
 * word only by compare-and-swap:
 *
 *   enter:  any word but (gen, REQ)        -> (gen, IN)
 *   exit:   (gen, IN)                      -> 0, or, if that fails because a
 *           kill came, (gen, IN|REQ)       -> (gen, REQ) and task_exit()
 *   kill:   (gen, IN)                      -> (gen, IN|REQ), then wait
 *           any word without gen's bits    -> (gen, REQ), then task_kill()
 *
 * So a kill either finds the task inside a section, and the task sees the
 * request at its exit at the latest, or claims the word first, and the task
 * cannot enter: there is no point at which task_kill() stops a task that is
 * inside one. The REQ bit stays after the task ends; the next occupant of the
 * slot has another generation.
 *
 * The nesting depth is the task's own and only it touches it.
 */

#include "kill_defer.h"

#include "config.h"
#include "debug.h"
#include "task.h"
#include "timer.h"
#include <stddef.h>

#define KD_IN   1u
#define KD_REQ  2u

static uint64_t kd_word[MAX_TASKS];

static struct {
    uint32_t gen;
    uint32_t depth;
} kd_depth[MAX_TASKS];

static uint32_t kd_wait_ms = KILL_DEFER_WAIT_MS;

static inline uint64_t kd_make(uint32_t gen, uint32_t bits)
{
    return ((uint64_t)gen << 32) | bits;
}

/* The bits `w` holds for the task of generation `gen`, 0 if it is another
 * occupant's word or empty. */
static inline uint32_t kd_bits(uint64_t w, uint32_t gen)
{
    return (uint32_t)(w >> 32) == gen ? (uint32_t)w & (KD_IN | KD_REQ) : 0u;
}

static bool kd_index(const struct task *t, uint32_t *idx)
{
    const struct task *base = task_slot(0);
    if (t == NULL || base == NULL || (uintptr_t)t < (uintptr_t)base) {
        return false;
    }
    const uintptr_t off = (uintptr_t)t - (uintptr_t)base;
    if (off % sizeof(struct task) != 0u || off / sizeof(struct task) >= MAX_TASKS) {
        return false;
    }
    *idx = (uint32_t)(off / sizeof(struct task));
    return true;
}

bool kill_defer_enter(void)
{
    struct task *self = task_current();
    uint32_t i;
    if (!kd_index(self, &i)) {
        return true;        /* not a task slot: nothing can kill it */
    }
    const uint32_t gen = self->generation;
    if (kd_depth[i].gen == gen && kd_depth[i].depth != 0u) {
        kd_depth[i].depth++;
        return true;
    }
    uint64_t w = __atomic_load_n(&kd_word[i], __ATOMIC_ACQUIRE);
    do {
        if (kd_bits(w, gen) & KD_REQ) {
            return false;   /* a kill is pending: take nothing */
        }
    } while (!__atomic_compare_exchange_n(&kd_word[i], &w, kd_make(gen, KD_IN), false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    kd_depth[i].gen = gen;
    kd_depth[i].depth = 1u;
    return true;
}

void kill_defer_exit(void)
{
    struct task *self = task_current();
    uint32_t i;
    if (!kd_index(self, &i)) {
        return;
    }
    const uint32_t gen = self->generation;
    if (kd_depth[i].gen != gen || kd_depth[i].depth == 0u) {
        return;             /* not in a section */
    }
    if (--kd_depth[i].depth != 0u) {
        return;
    }
    uint64_t w = kd_make(gen, KD_IN);
    if (__atomic_compare_exchange_n(&kd_word[i], &w, 0u, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return;
    }
    /* A kill came while the section ran: everything it took is released, so
     * end the task as the kill would have. */
    if (__atomic_load_n(&self->pi_mutexes_held, __ATOMIC_RELAXED) != 0) {
        /* Held since before the section (a section releases what it takes).
         * task_kill() refuses such a task, and so does this: the request is
         * dropped and task_kill_deferring() returns TASK_KILL_HOLDS_LOCK. */
        __atomic_store_n(&kd_word[i], 0u, __ATOMIC_RELEASE);
        WARN("kill of task '%s' (id=%u) refused at the end of its prompt: it "
             "holds a pi_mutex", self->name, self->id);
        return;
    }
    /* Keep REQ: a second kill then waits for this end instead of racing it
     * with task_kill(). */
    __atomic_store_n(&kd_word[i], kd_make(gen, KD_REQ), __ATOMIC_RELEASE);
    task_exit();
}

bool kill_defer_requested(void)
{
    const struct task *self = task_current();
    uint32_t i;
    if (!kd_index(self, &i)) {
        return false;
    }
    return (kd_bits(__atomic_load_n(&kd_word[i], __ATOMIC_ACQUIRE), self->generation) &
            KD_REQ) != 0u;
}

int task_kill_deferring(struct task *t, uint32_t generation)
{
    uint32_t i;
    if (t == NULL || t == task_current() || is_idle_task(t) || !kd_index(t, &i)) {
        return task_kill(t, generation);    /* its refusals */
    }
    const uint64_t t0 = timer_get_count();
    const uint64_t limit = (uint64_t)__atomic_load_n(&kd_wait_ms, __ATOMIC_RELAXED) *
                           timer_get_frequency() / 1000u;
    bool requested = false;
    for (;;) {
        if (__atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) != generation) {
            return requested ? TASK_KILL_OK : TASK_KILL_GONE;
        }
        uint64_t w = __atomic_load_n(&kd_word[i], __ATOMIC_ACQUIRE);
        const uint32_t bits = kd_bits(w, generation);
        if (bits & KD_REQ) {
            /* Requested, by this call or another kill: wait for the task to
             * leave its section and end. */
            requested = true;
            if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
                (void)task_destroy_gen(t, generation);
            } else if (timer_get_count() - t0 > limit) {
                return TASK_KILL_PENDING;
            }
            task_sleep_ms(1);
            continue;
        }
        if (bits & KD_IN) {
            /* Inside a section. Ask; the prompt stops as for `slm stop`. */
            (void)__atomic_compare_exchange_n(&kd_word[i], &w,
                                              kd_make(generation, KD_IN | KD_REQ), false,
                                              __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            continue;
        }
        /* Outside: claim the word so the task cannot enter, then kill. */
        if (!__atomic_compare_exchange_n(&kd_word[i], &w, kd_make(generation, KD_REQ), false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            continue;
        }
        const int rc = task_kill(t, generation);
        if (rc != TASK_KILL_OK && rc != TASK_KILL_ALREADY && rc != TASK_KILL_GONE) {
            /* Refused or failed: the task lives on and may prompt again. */
            uint64_t mine = kd_make(generation, KD_REQ);
            (void)__atomic_compare_exchange_n(&kd_word[i], &mine, 0u, false,
                                              __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        }
        return rc;
    }
}

#if defined(ENABLE_BOOT_TESTS)
void kill_defer_set_wait_ms_for_test(uint32_t ms)
{
    __atomic_store_n(&kd_wait_ms, ms != 0u ? ms : KILL_DEFER_WAIT_MS, __ATOMIC_RELAXED);
}

bool kill_defer_in_section_for_test(const struct task *t, uint32_t generation)
{
    uint32_t i;
    return kd_index(t, &i) &&
           (kd_bits(__atomic_load_n(&kd_word[i], __ATOMIC_ACQUIRE), generation) & KD_IN);
}

bool kill_defer_pending_for_test(const struct task *t, uint32_t generation)
{
    uint32_t i;
    return kd_index(t, &i) &&
           (kd_bits(__atomic_load_n(&kd_word[i], __ATOMIC_ACQUIRE), generation) & KD_REQ);
}
#endif
