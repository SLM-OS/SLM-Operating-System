/*
 * shell_session.c - Session pool and per-task session lookup
 *
 * Provides the console session (always present, UART-backed) and a
 * fixed pool for TCP sessions. The bind-to-task mapping lets
 * shell_puts/shell_printf discover which session is running without
 * threading a shell_session* through every command handler.
 *
 * Concurrency model for sessions_by_task[]:
 *   - Indexed by task-table slot (shell_session_task_slot), never by task id:
 *     ids are monotonic and pass MAX_TASKS after a few dozen tasks, and
 *     until #1392 a bind for such a task was dropped, leaving it on the
 *     console session (its banner went to the UART, it read UART input
 *     beside the serial shell, and it never returned its pool slot).
 *     The task's generation is recorded with the binding, so a recycled
 *     slot does not inherit a binding its previous task left behind.
 *   - Each task only writes its own slot (via shell_session_bind or
 *     shell_session_unbind from the task that will own / has owned
 *     the binding).
 *   - Each task's shell_* wrappers read only its own slot (via
 *     task_current()).
 *   - Aligned pointer reads/writes are atomic on both targets (ARM64
 *     and x86-64 guarantee single-machine-word accesses tear-free).
 *   - Therefore no lock is required between a read and a write of
 *     the same slot, and cross-slot accesses never collide.
 *
 *   The TCP pool (tcp_session_pool) is serialized with pool_lock
 *   because its allocation/free path runs on net_pump while the
 *   teardown path runs on the shell task.
 */

#include "shell_session.h"
#include "shell_io.h"
#include "task.h"
#include "config.h"
#include "kill_defer.h"
#include "lua_slm.h"
#include "spinlock.h"
#include "string.h"
#include "timer.h"

#include <stddef.h>

/* Map from task-table slot to the session bound to the task in it, with
 * that task's generation at bind time; NULL for non-shell tasks. */
static struct shell_session *sessions_by_task[MAX_TASKS];
static uint32_t sessions_gen[MAX_TASKS];

uint32_t shell_session_task_slot(const struct task *t)
{
    /* task_slot() hands out &task_table[i], so a task's slot is its
     * offset from slot 0. Anything outside the table is MAX_TASKS. */
    const struct task *base = task_slot(0);
    if (t == NULL || base == NULL) {
        return MAX_TASKS;
    }
    uintptr_t p = (uintptr_t)t;
    uintptr_t b = (uintptr_t)base;
    if (p < b) {
        return MAX_TASKS;
    }
    uintptr_t off = p - b;
    if (off % sizeof(struct task) != 0 ||
        off / sizeof(struct task) >= (uintptr_t)MAX_TASKS) {
        return MAX_TASKS;
    }
    return (uint32_t)(off / sizeof(struct task));
}

/* Binds shell_session_bind could not record (#1392 diagnostics). */
static uint32_t bind_refused;

uint32_t shell_session_bind_refused(void)
{
    return __atomic_load_n(&bind_refused, __ATOMIC_RELAXED);
}

/* Singleton console session (UART-backed). */
static struct shell_session console_session;
static bool                  console_session_ready;
#if defined(ENABLE_BOOT_TESTS)
/* shell_session_test_set_console_stand_in(); test kernels only. */
static struct shell_session *console_stand_in;
#endif

/* Pool for non-console (currently TCP) sessions. id field is the slot
 * index + 1 so 0 stays reserved for the console. Alloc walks the pool
 * looking for !in_use slots; a spinlock serializes alloc/free so the
 * accept callback (net_pump ctx) and a session-teardown path on the
 * shell task can't race. */
static struct shell_session tcp_session_pool[MAX_TCP_SHELL_SESSIONS];
static DEFINE_SPINLOCK(pool_lock);

static void session_reset_defaults(struct shell_session *s)
{
    s->cwd[0]             = '/';
    s->cwd[1]             = '\0';
    s->lua                = NULL;
    s->window_cols        = SHELL_DEFAULT_COLS;
    s->window_rows        = SHELL_DEFAULT_ROWS;
    s->term_type[0]       = '\0';
    s->interrupt_requested = false;
    memset(&s->xput, 0, sizeof(s->xput));
    /* Explicit "no LittleFS handle held" sentinel — `0` is a valid
     * file-handle value, so we can't rely on the memset above. */
    s->xput.fd = -1;

    /* Wipe any stale recall ring left behind from a previous occupant
     * of this pool slot, then put the cursor on the live edit buffer
     * so the next up arrow starts from the most recent entry rather
     * than mid-browse (#434). */
    memset(&s->history, 0, sizeof(s->history));
    s->history.cursor = -1;

    /* Drop any prefetched-but-unconsumed input bytes from the prior
     * occupant. A new session starts with an empty prefetch and
     * shell_read_command refills on first read (#597). */
    s->read_prefetch_pos = 0;
    s->read_prefetch_len = 0;
    s->read_after_cr = false;

    s->task_token = 0;
}

void shell_session_init(void)
{
    if (console_session_ready) {
        return;
    }

    console_session.id         = 0;
    console_session.io         = shell_io_uart();
    console_session.owner_task = NULL;
    console_session.in_use     = true;
    session_reset_defaults(&console_session);

    console_session_ready = true;
}

struct shell_session *shell_session_console(void)
{
    if (!console_session_ready) {
        shell_session_init();
    }
    return &console_session;
}

void shell_session_bind(struct task *t, struct shell_session *s)
{
    if (!t) {
        return;
    }
    uint32_t idx = shell_session_task_slot(t);
    if (idx >= MAX_TASKS) {
        /* Not a task_table entry: nothing to index. Counted, because a
         * bind dropped here leaves the task on the console session. */
        __atomic_fetch_add(&bind_refused, 1u, __ATOMIC_RELAXED);
        return;
    }
    sessions_gen[idx] = t->generation;
    sessions_by_task[idx] = s;
    if (s) {
        s->owner_task = t;
        if (t == task_current()) {
            s->task_token = kill_defer_task_token();
        }
    }
}

void shell_session_unbind(struct task *t)
{
    uint32_t idx = shell_session_task_slot(t);
    if (idx >= MAX_TASKS) {
        return;
    }
    struct shell_session *s = sessions_by_task[idx];
    sessions_by_task[idx] = NULL;
    if (s && s->owner_task == t) {
        s->owner_task = NULL;
    }
}

struct shell_session *shell_session_current(void)
{
    struct task *t = task_current();
    uint32_t idx = shell_session_task_slot(t);
    if (idx < MAX_TASKS) {
        struct shell_session *s = sessions_by_task[idx];
        if (s && sessions_gen[idx] == t->generation) {
            return s;
        }
    }
    /* No binding — fall back to the console session. Lazily initialize
     * it if needed so test harnesses that call shell_execute without
     * a preceding shell_init() still get a valid session. */
    if (!console_session_ready) {
        shell_session_init();
    }
    return &console_session;
}

bool shell_session_on_console(void)
{
    struct task *t = task_current();
    uint32_t idx = shell_session_task_slot(t);
    if (idx >= MAX_TASKS) {
        return false;
    }
    /* The binding itself, not shell_session_current(): that returns the
     * console session for every task without one, and a task that a
     * network session started (slm.task_create) has none. */
    if (sessions_gen[idx] != t->generation) {
        return false;
    }
    struct shell_session *s = sessions_by_task[idx];
#if defined(ENABLE_BOOT_TESTS)
    if (s != NULL && s == console_stand_in) {
        return true;
    }
#endif
    return s == &console_session;
}

struct shell_session *shell_session_bound(struct task *t)
{
    uint32_t idx = shell_session_task_slot(t);
    if (idx >= MAX_TASKS || sessions_gen[idx] != t->generation) {
        return NULL;
    }
    return sessions_by_task[idx];
}

void shell_session_rebind(struct task *t, struct shell_session *was)
{
    if (shell_session_bound(t) == was) {
        return;
    }
    if (was != NULL) {
        shell_session_bind(t, was);
    } else {
        shell_session_unbind(t);
    }
}

#if defined(ENABLE_BOOT_TESTS)
void shell_session_test_set_console_stand_in(struct shell_session *s)
{
    console_stand_in = s;
}
#endif

bool shell_session_is_mine(const struct shell_session *s)
{
    struct task *t = task_current();
    uint32_t idx = shell_session_task_slot(t);
    return idx < MAX_TASKS && s->owner_task == t &&
           sessions_by_task[idx] == s && sessions_gen[idx] == t->generation;
}

bool shell_session_closed(void)
{
    struct shell_session *s = shell_session_current();
    return s->io && s->io->is_open && !s->io->is_open(s->io);
}

bool shell_session_sleep_ms(uint32_t ms)
{
    struct shell_session *s = shell_session_current();
    if (s->id == 0) {                   /* console or background task */
        task_sleep_ms(ms);
        return true;
    }
    const uint64_t per_ms = timer_get_frequency() / 1000u;
    const uint64_t start = timer_get_count();
    while (!shell_session_closed()) {
        const uint64_t slept = (timer_get_count() - start) / per_ms;
        if (slept >= ms) {
            return true;
        }
        const uint64_t left = ms - slept;
        task_sleep_ms(left < SHELL_SLEEP_SLICE_MS ? (uint32_t)left
                                                  : SHELL_SLEEP_SLICE_MS);
    }
    return false;
}

struct shell_session *shell_session_alloc(void)
{
    irq_flags_t flags = spin_lock_irqsave(&pool_lock);
    for (uint32_t i = 0; i < MAX_TCP_SHELL_SESSIONS; i++) {
        struct shell_session *s = &tcp_session_pool[i];
        if (!s->in_use) {
            s->in_use     = true;
            s->id         = i + 1;   /* 0 reserved for console */
            s->io         = NULL;
            s->owner_task = NULL;
            session_reset_defaults(s);
            spin_unlock_irqrestore(&pool_lock, flags);
            return s;
        }
    }
    spin_unlock_irqrestore(&pool_lock, flags);
    return NULL;
}

uint32_t shell_session_pool_in_use(void)
{
    uint32_t n = 0;
    irq_flags_t flags = spin_lock_irqsave(&pool_lock);
    for (uint32_t i = 0; i < MAX_TCP_SHELL_SESSIONS; i++) {
        if (tcp_session_pool[i].in_use) {
            n++;
        }
    }
    spin_unlock_irqrestore(&pool_lock, flags);
    return n;
}

void shell_session_task_killed(struct shell_session *s)
{
    lua_slm_drop_task_states(s->task_token);
    s->lua = NULL;
}

void shell_session_close_resources(struct shell_session *s)
{
    /* Close any held xput fd before tearing down the session.
     * Without this, a peer that opens an `xput begin` and
     * disconnects before `xput finish` (or before a chunk-error
     * recovery path runs) leaks one of the LFS_SLM_MAX_FILES = 4
     * LittleFS file handles per failed session. After 4 such
     * teardowns the mount is wedged and every subsequent open
     * returns LFS_ERR_NOMEM. Run this OUTSIDE pool_lock — the
     * close path takes the LFS mount's own spinlock and we
     * don't want to nest. */
    shell_xput_session_close_for(s);
    shell_bin_xfer_release_task(s->task_token);
    if (s->lua) {
        lua_slm_session_close((lua_State *)s->lua);
        s->lua = NULL;
    }
}

void shell_session_free(struct shell_session *s)
{
    if (!s || s == &console_session) {
        return;
    }
    shell_session_close_resources(s);
    irq_flags_t flags = spin_lock_irqsave(&pool_lock);
    s->in_use     = false;
    s->io         = NULL;
    s->owner_task = NULL;
    spin_unlock_irqrestore(&pool_lock, flags);
}

bool shell_interrupt_requested(void)
{
    struct shell_session *s = shell_session_current();
    return s && s->interrupt_requested;
}

void shell_clear_interrupt(void)
{
    struct shell_session *s = shell_session_current();
    if (s) {
        s->interrupt_requested = false;
    }
}
