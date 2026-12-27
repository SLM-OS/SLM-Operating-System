/*
 * kill_defer.c — sections a kill waits for (#1636, #1641). See kill_defer.h.
 *
 * One 64-bit word per task slot:
 *
 *   63..32  the generation of the task it describes
 *   31..8   \ who requested the kill: the low 24 bits of that task's
 *    7..2   / generation, and its slot
 *    1      KD_REQ, a kill is requested
 *    0      KD_IN, inside a section
 *
 * A word whose generation is not the slot's current one belongs to an earlier
 * occupant and means nothing. Both sides change the word only by
 * compare-and-swap:
 *
 *   enter:  any word but (gen, REQ)        -> (gen, IN)
 *   exit:   (gen, IN)                      -> 0, or, if that fails because a
 *           kill came, (gen, IN|REQ)       -> (gen, REQ) and task_exit()
 *   kill:   (gen, IN)                      -> (gen, IN|REQ), then wait
 *           any word without gen's bits    -> (gen, REQ), then task_kill()
 *
 * So a kill either finds the task inside a section, and the task sees the
 * request at its exit at the latest, or claims the word first, and the task
 * cannot enter: task_kill() stops a task inside a section only once the wait
 * is over. The REQ bit stays after the task ends; the next occupant of the
 * slot has another generation.
 *
 * (gen, REQ) without IN is a killer's claim, and the killer's name is in it
 * because the killer can itself be stopped between the claim and its
 * task_kill() (#1641). A claim whose killer is gone, on a task that is not
 * TERMINATED, binds nobody: the target may enter a section, and the next
 * kill takes the claim over. The claim stays when task_kill() marked the task
 * TERMINATED but could not get it off its CPU (TASK_KILL_LEAKED): that task
 * may still run up to its next schedule(), and must take nothing there.
 *
 * The nesting depth is the task's own and only it touches it.
 */

#include "kill_defer.h"

#include "config.h"
#include "debug.h"
#include "pi_mutex.h"
#include "session_reap.h"
#include "slm_ffi.h"
#include "string.h"
#include "task.h"
#include "timer.h"
#include <stddef.h>

#define KD_IN           1u
#define KD_REQ          2u
#define KD_BITS         (KD_IN | KD_REQ)
#define KD_BY_SHIFT     2u
#define KD_BY_IDX_BITS  6u
#define KD_BY_GEN_MASK  0xffffffu

static_assert(MAX_TASKS <= (1u << KD_BY_IDX_BITS), "a claimant's slot must fit the word");

/* How much longer than its wait a kill tries to stop a task that holds a
 * pi_mutex it took inside its section. */
#define KD_FORCE_RETRY_MS   1000u

static uint64_t kd_word[MAX_TASKS];

/* Written by the task itself, before the compare-and-swap that publishes IN.
 * A killer reads outer_mutexes and bound_ms after it read IN. */
static struct {
    uint32_t gen;
    uint32_t depth;
    uint32_t bound_ms;          /* kill_defer_set_bound_ms(); 0: the default */
    uint8_t outer_mutexes;      /* pi_mutexes held when the section opened */
    uint32_t unforced;          /* depth of kill_defer_enter_unforced(); own use */
} kd_section[MAX_TASKS];

/* Held by the slot's task while `unforced` is not 0: task_kill() refuses a
 * task that holds a pi_mutex. Nobody waits for one. */
static pi_mutex_t kd_no_force[MAX_TASKS];

static uint32_t kd_wait_ms = KILL_DEFER_WAIT_MS;

#if defined(ENABLE_BOOT_TESTS)
static bool kd_hold_claim;
static bool kd_claim_held;
static bool kd_ignore_bounds;
static void (*kd_gone_hook)(void);
#endif

static inline uint64_t kd_make(uint32_t gen, uint32_t bits)
{
    return ((uint64_t)gen << 32) | bits;
}

/* The bits `w` holds for the task of generation `gen`, 0 if it is another
 * occupant's word or empty. */
static inline uint32_t kd_bits(uint64_t w, uint32_t gen)
{
    return (uint32_t)(w >> 32) == gen ? (uint32_t)w & KD_BITS : 0u;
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

/* (gen, bits) requested by the task in slot `by`. */
static uint64_t kd_request(uint32_t gen, uint32_t bits, uint32_t by)
{
    const uint32_t by_gen = task_slot(by)->generation & KD_BY_GEN_MASK;
    return kd_make(gen, bits | (((by_gen << KD_BY_IDX_BITS) | by) << KD_BY_SHIFT));
}

/* TERMINATED (or being reclaimed) and off its CPU. TERMINATED alone is not
 * enough: the task runs on until its next schedule().
 *
 * To ask whether a task of a given generation is gone, call this first and
 * compare the generation after it. The slot can be reclaimed and reused at any
 * time: the generation changes before the next task's state is stored, so a
 * reader that sees the next task's state also sees its generation. The other
 * way round, it could take the old generation and the new state for a task
 * that lives. */
static bool kd_stopped(const struct task *t)
{
    const task_state_t st = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
    return (st == TASK_TERMINATED || st == TASK_DESTROYED) &&
           __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0;
}

/* Whether the task that made request `w` can no longer act on it. */
static bool kd_requester_gone(uint64_t w)
{
    const uint32_t by = (uint32_t)w >> KD_BY_SHIFT;
    const struct task *t = task_slot(by & ((1u << KD_BY_IDX_BITS) - 1u));
    if (t == NULL) {
        return true;
    }
    return kd_stopped(t) ||
           (__atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) & KD_BY_GEN_MASK) !=
               by >> KD_BY_IDX_BITS;
}

/* A claim nobody will act on, on a task that lives. */
static bool kd_claim_is_dead(uint64_t w, const struct task *target)
{
    /* The claimant first: once it is gone it changes the target no more. */
    if (!kd_requester_gone(w)) {
        return false;
    }
    const task_state_t st = __atomic_load_n(&target->state, __ATOMIC_ACQUIRE);
    return st != TASK_TERMINATED && st != TASK_DESTROYED;
}

uint64_t kill_defer_token_of(const struct task *t)
{
    uint32_t i;
    if (!kd_index(t, &i)) {
        return KILL_DEFER_NO_TASK;
    }
    return ((uint64_t)t->generation << 32) | (i + 1u);
}

uint64_t kill_defer_task_token(void)
{
    return kill_defer_token_of(task_current());
}

uint64_t kill_defer_task_token_of(const struct task *t, uint32_t generation)
{
    uint32_t i;
    if (!kd_index(t, &i)) {
        return KILL_DEFER_NO_TASK;
    }
    return ((uint64_t)generation << 32) | (i + 1u);
}

bool kill_defer_task_gone(uint64_t token)
{
    const uint32_t slot = (uint32_t)token;
    if (slot == 0u || slot > MAX_TASKS) {
        return false;
    }
    const struct task *t = task_slot(slot - 1u);
    if (t == NULL) {
        return false;
    }
    if (kd_stopped(t)) {
        return true;
    }
#if defined(ENABLE_BOOT_TESTS)
    void (*hook)(void) = __atomic_exchange_n(&kd_gone_hook, NULL, __ATOMIC_ACQ_REL);
    if (hook) {
        hook();
    }
#endif
    return __atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) != (uint32_t)(token >> 32);
}

bool kill_defer_enter(void)
{
    struct task *self = task_current();
    uint32_t i;
    if (!kd_index(self, &i)) {
        return true;        /* not a task slot: nothing can kill it */
    }
    const uint32_t gen = self->generation;
    if (kd_section[i].gen == gen && kd_section[i].depth != 0u) {
        kd_section[i].depth++;
        return true;
    }
    /* No killer reads these before it reads IN below. */
    __atomic_store_n(&kd_section[i].bound_ms, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&kd_section[i].outer_mutexes,
                     __atomic_load_n(&self->pi_mutexes_held, __ATOMIC_RELAXED),
                     __ATOMIC_RELAXED);
    uint64_t w = __atomic_load_n(&kd_word[i], __ATOMIC_ACQUIRE);
    do {
        if ((kd_bits(w, gen) & KD_REQ) && !kd_claim_is_dead(w, self)) {
            return false;   /* a kill is pending: take nothing */
        }
    } while (!__atomic_compare_exchange_n(&kd_word[i], &w, kd_make(gen, KD_IN), false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    kd_section[i].gen = gen;
    kd_section[i].depth = 1u;
    kd_section[i].unforced = 0u;
    return true;
}

bool kill_defer_enter_unforced(void)
{
    if (!kill_defer_enter()) {
        return false;
    }
    uint32_t i;
    if (kd_index(task_current(), &i) && kd_section[i].unforced++ == 0u) {
        /* A task stopped by scheduler_terminate_task() can have left it
         * locked to the next one in its slot. */
        pi_mutex_init(&kd_no_force[i]);
        pi_mutex_lock(&kd_no_force[i]);
    }
    return true;
}

void kill_defer_exit_unforced(void)
{
    uint32_t i;
    if (kd_index(task_current(), &i) && --kd_section[i].unforced == 0u) {
        pi_mutex_unlock(&kd_no_force[i]);
    }
    kill_defer_exit();
}

void kill_defer_set_bound_ms(uint32_t ms)
{
    const struct task *self = task_current();
    uint32_t i;
    if (kd_index(self, &i) && kd_section[i].gen == self->generation &&
        kd_section[i].depth != 0u) {
        __atomic_store_n(&kd_section[i].bound_ms, ms, __ATOMIC_RELEASE);
    }
}

void kill_defer_exit(void)
{
    struct task *self = task_current();
    uint32_t i;
    if (!kd_index(self, &i)) {
        return;
    }
    const uint32_t gen = self->generation;
    if (kd_section[i].gen != gen || kd_section[i].depth == 0u) {
        return;             /* not in a section */
    }
    if (--kd_section[i].depth != 0u) {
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
        /* Taken inside the section and kept (one held before it is refused
         * at the request). task_kill() refuses such a task, and so does this:
         * the request is dropped and task_kill_deferring() returns
         * TASK_KILL_HOLDS_LOCK. */
        __atomic_store_n(&kd_word[i], 0u, __ATOMIC_RELEASE);
        WARN("kill of task '%s' (id=%u) refused at the end of its "
             "kill-deferred section (an SLM prompt, an SSH login): it holds "
             "a pi_mutex", self->name, self->id);
        return;
    }
    /* Keep REQ, now requested by this task: a second kill then waits for this
     * end instead of racing it with task_kill(). */
    __atomic_store_n(&kd_word[i], kd_request(gen, KD_REQ, i), __ATOMIC_RELEASE);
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

static uint64_t kd_ticks(uint32_t ms)
{
    return (uint64_t)ms * timer_get_frequency() / 1000u;
}

/* The task is out of time: stop it where it is. Returns true with the kill's
 * result in *rc, false to look at the task again. */
static bool kd_force(struct task *t, uint32_t generation, uint32_t waited_ms,
                     bool last_try, int *rc)
{
    /* The slot is cleared by the time there is something to report. */
    char name[sizeof(t->name)];
    const uint32_t id = t->id;
    strncpy(name, t->name, sizeof(name) - 1u);
    name[sizeof(name) - 1u] = '\0';

    const int r = task_kill(t, generation);
    switch (r) {
    case TASK_KILL_OK:
        WARN("kill: task '%s' (id=%u) did not stop within %u ms; killed "
             "without its cleanup (#1641)", name, id, waited_ms);
        *rc = TASK_KILL_FORCED;
        return true;
    case TASK_KILL_LEAKED:
        WARN("kill: task '%s' (id=%u) did not stop within %u ms and does not "
             "leave its CPU; what it holds stays taken until it does (#1641)",
             name, id, waited_ms);
        *rc = r;
        return true;
    case TASK_KILL_GONE:
    case TASK_KILL_ALREADY:
        return false;           /* it ended by itself just now */
    case TASK_KILL_HOLDS_LOCK:
        if (!last_try) {
            return false;       /* perhaps for a moment only */
        }
        waited_ms += KD_FORCE_RETRY_MS;
        break;
    default:
        break;
    }
    WARN("kill: task '%s' (id=%u) did not stop within %u ms and cannot be "
         "killed by force (%d%s); it ends when its kill-deferred section "
         "(an SLM prompt, an SSH login) does", name, id,
         waited_ms, r, r == TASK_KILL_HOLDS_LOCK ? ": it holds a pi_mutex" : "");
    *rc = TASK_KILL_PENDING;
    return true;
}

static int kill_deferring(struct task *t, uint32_t generation, uint32_t i, uint32_t wait_ms)
{
    uint32_t me;
    if (!kd_index(task_current(), &me)) {
        me = i;             /* no task to name: a claim that never goes stale */
    }
    const uint64_t t0 = timer_get_count();
    bool requested = false;
    for (;;) {
        if (__atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) != generation) {
            return requested ? TASK_KILL_OK : TASK_KILL_GONE;
        }
        uint64_t w = __atomic_load_n(&kd_word[i], __ATOMIC_ACQUIRE);
        const uint32_t bits = kd_bits(w, generation);
        const uint64_t waited = timer_get_count() - t0;
        if ((bits & KD_REQ) && ((bits & KD_IN) || !kd_claim_is_dead(w, t))) {
            /* Requested, by this call or another kill: wait for the task to
             * leave its section and end. */
            uint32_t ms = wait_ms;
#if defined(ENABLE_BOOT_TESTS)
            const bool use_bound = !__atomic_load_n(&kd_ignore_bounds, __ATOMIC_RELAXED);
#else
            const bool use_bound = true;
#endif
            if ((bits & KD_IN) && use_bound) {
                const uint32_t bound = __atomic_load_n(&kd_section[i].bound_ms, __ATOMIC_ACQUIRE);
                ms = bound > ms ? bound : ms;
            }
            const bool late = waited > kd_ticks(ms);
            requested = true;
            if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
                (void)task_destroy_gen(t, generation);      /* waits up to 2 s */
                if (late && __atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) == generation) {
                    return TASK_KILL_LEAKED;
                }
            } else if (late) {
                int rc;
                if (!(bits & KD_IN)) {
                    return TASK_KILL_PENDING;   /* another kill is at it */
                }
                if (kd_force(t, generation, ms,
                             waited > kd_ticks(ms) + kd_ticks(KD_FORCE_RETRY_MS), &rc)) {
                    return rc;
                }
            }
            task_sleep_ms(1);
            continue;
        }
        if (bits & KD_IN) {
            /* Inside a section. A pi_mutex held since before it cannot be
             * given back by the section's return path, so task_kill() would
             * refuse at the end: refuse now, and let the prompt go on. */
            if (__atomic_load_n(&kd_section[i].outer_mutexes, __ATOMIC_ACQUIRE) != 0u &&
                __atomic_load_n(&t->pi_mutexes_held, __ATOMIC_RELAXED) != 0u) {
                if (__atomic_load_n(&kd_word[i], __ATOMIC_ACQUIRE) == w) {
                    return TASK_KILL_HOLDS_LOCK;
                }
                continue;           /* that section is over */
            }
            /* Ask; the prompt stops as for `slm stop`. */
            (void)__atomic_compare_exchange_n(&kd_word[i], &w,
                                              kd_request(generation, KD_IN | KD_REQ, me), false,
                                              __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            continue;
        }
        /* Outside, or claimed by a kill that is gone: claim the word so the
         * task cannot enter, then kill. */
        uint64_t mine = kd_request(generation, KD_REQ, me);
        if (!__atomic_compare_exchange_n(&kd_word[i], &w, mine, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            continue;
        }
#if defined(ENABLE_BOOT_TESTS)
        while (__atomic_load_n(&kd_hold_claim, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&kd_claim_held, true, __ATOMIC_RELEASE);
            task_sleep_ms(1);
        }
        __atomic_store_n(&kd_claim_held, false, __ATOMIC_RELEASE);
#endif
        const int rc = task_kill(t, generation);
        if (rc == TASK_KILL_REFUSED || rc == TASK_KILL_HOLDS_LOCK || rc == TASK_KILL_BUSY ||
            rc == TASK_KILL_INCONSISTENT) {
            /* The task lives on and may prompt again. Not for LEAKED: that
             * task is TERMINATED and may still run for a moment, and must
             * not open a section there. */
            (void)__atomic_compare_exchange_n(&kd_word[i], &mine, 0u, false,
                                              __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        }
        /* Ended by the request while this looked at its word. */
        return rc == TASK_KILL_GONE && requested ? TASK_KILL_OK : rc;
    }
}

int task_kill_deferring_wait(struct task *t, uint32_t generation, uint32_t wait_ms)
{
    uint32_t i;
    if (t == NULL || t == task_current() || is_idle_task(t) || !kd_index(t, &i)) {
        return task_kill(t, generation);    /* its refusals */
    }
    if (wait_ms == 0u) {
        wait_ms = __atomic_load_n(&kd_wait_ms, __ATOMIC_RELAXED);
    }
    const int rc = kill_deferring(t, generation, i, wait_ms);
    /* A task stopped by force, or killed outside a section while it held the
     * registry lock, left things behind. After a clean end this finds
     * nothing. */
    (void)rust_slm_recover_killed();
    /* A shell session's task leaves its file handles and connection to the
     * release task (#1802). */
    session_reap_poll();
    return rc;
}

int task_kill_deferring(struct task *t, uint32_t generation)
{
    return task_kill_deferring_wait(t, generation, 0u);
}

#if defined(ENABLE_BOOT_TESTS)
void kill_defer_gone_hook_for_test(void (*hook)(void))
{
    __atomic_store_n(&kd_gone_hook, hook, __ATOMIC_RELEASE);
}

void kill_defer_set_wait_ms_for_test(uint32_t ms)
{
    __atomic_store_n(&kd_wait_ms, ms != 0u ? ms : KILL_DEFER_WAIT_MS, __ATOMIC_RELAXED);
    __atomic_store_n(&kd_ignore_bounds, ms != 0u, __ATOMIC_RELAXED);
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

void kill_defer_hold_claim_for_test(bool on)
{
    __atomic_store_n(&kd_hold_claim, on, __ATOMIC_RELEASE);
    if (!on) {
        /* A killer stopped in the hold leaves this set. */
        __atomic_store_n(&kd_claim_held, false, __ATOMIC_RELEASE);
    }
}

bool kill_defer_claim_held_for_test(void)
{
    return __atomic_load_n(&kd_claim_held, __ATOMIC_ACQUIRE);
}
#endif
