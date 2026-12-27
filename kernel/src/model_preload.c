/*
 * model_preload.c - load an ONNX model in a background task (#64, #1869).
 * See model_preload.h.
 *
 * What a preload task holds, and who gives it back when it is killed:
 *   - The slot: whoever looks at the slots next (preload_reap_locked()).
 *   - The file buffer, and the locks and memory of the file system and the
 *     loader: only the task itself can. So the load runs in a section that a
 *     kill never stops by force (kill_defer.h); it always ends by itself.
 */

#include "model_preload.h"

#include "kill_defer.h"
#include "pmm.h"
#include "sched.h"
#include "shell_internal.h"     /* shell_resolve_path */
#include "spinlock.h"
#include "string.h"
#include "task.h"
#include "uart.h"
#include <stddef.h>

/* As KILL_BOUND_LONG_MS in runtime/src/kernel_ffi.rs: reading the file and
 * the load do not poll for a kill, and end by themselves. */
#define PRELOAD_KILL_BOUND_MS   20000u

struct preload_slot {
    enum model_preload_state state;
    int result;
    uint64_t load_id;                   /* DONE: RustModelInfo.load_id of the model */
    uint64_t ticket;                    /* 0: none */
    uint64_t owner;                     /* LOADING: its task's token; the starter's at first */
    char key[VFS_MAX_PATH];             /* preload_key() */
    char why[MODEL_LOAD_FAILURE_LEN];
};

#define BUILTIN_KEY     "mnist"         /* no path: those start with '/' */

/* Everything below is under preload_lock; nothing under it may block or
 * print. */
static DEFINE_SPINLOCK(preload_lock);
static struct preload_slot preload_slots[MODEL_PRELOAD_MAX];
static uint64_t preload_last_ticket;

#if defined(ENABLE_BOOT_TESTS)
static uint32_t preload_hold_at;        /* __atomic access only */
static uint32_t preload_held;

void model_preload_hold_for_test(enum model_preload_hold at)
{
    __atomic_store_n(&preload_held, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&preload_hold_at, (uint32_t)at, __ATOMIC_RELEASE);
}

uint32_t model_preload_held_for_test(void)
{
    return __atomic_load_n(&preload_held, __ATOMIC_ACQUIRE);
}

static void preload_test_hold(enum model_preload_hold at)
{
    bool counted = false;
    while (__atomic_load_n(&preload_hold_at, __ATOMIC_ACQUIRE) == (uint32_t)at &&
           !(at == MODEL_PRELOAD_HOLD_BUFFER && kill_defer_requested())) {
        if (!counted) {
            counted = true;
            __atomic_fetch_add(&preload_held, 1u, __ATOMIC_ACQ_REL);
        }
        task_sleep_ms(1);
    }
}
#endif

static void preload_end_locked(struct preload_slot *s, int result, const char *why)
{
    s->state = result >= 0 ? MODEL_PRELOAD_DONE : MODEL_PRELOAD_FAILED;
    s->result = result;
    strncpy(s->why, why, sizeof(s->why) - 1u);
    s->why[sizeof(s->why) - 1u] = '\0';
}

/* Ends the loads whose task was killed. Called before every other look at the
 * slots, so that a killed task needs no code of its own to run, neither in
 * itself nor in its killer. */
static void preload_reap_locked(void)
{
    for (int i = 0; i < MODEL_PRELOAD_MAX; i++) {
        struct preload_slot *s = &preload_slots[i];
        if (s->state == MODEL_PRELOAD_LOADING && kill_defer_task_gone(s->owner)) {
            preload_end_locked(s, -1, "its task was killed");
        }
    }
}

static struct preload_slot *preload_find_locked(uint64_t ticket)
{
    preload_reap_locked();
    for (int i = 0; ticket != 0 && i < MODEL_PRELOAD_MAX; i++) {
        if (preload_slots[i].ticket == ticket) {
            return &preload_slots[i];
        }
    }
    return NULL;
}

static uint64_t preload_find_loading_locked(const char *key)
{
    preload_reap_locked();
    for (int i = 0; i < MODEL_PRELOAD_MAX; i++) {
        if (preload_slots[i].state == MODEL_PRELOAD_LOADING &&
            strcmp(preload_slots[i].key, key) == 0) {
            return preload_slots[i].ticket;
        }
    }
    return 0;
}

/* End the load `ticket` names. For its owner: it is LOADING until then. */
static void preload_end(uint64_t ticket, int result, uint64_t load_id, const char *why)
{
    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    struct preload_slot *s = preload_find_locked(ticket);
    if (s && s->state == MODEL_PRELOAD_LOADING) {
        preload_end_locked(s, result, why);
        s->load_id = load_id;
    }
    spin_unlock_irqrestore(&preload_lock, flags);
}

/* The registry's lock keeps no record of a holder that is killed, so every
 * look at the registry is in a section that no kill stops by force. Returns
 * -1 also when the caller is being killed. */
static int preload_registry_find(const char *name, uint64_t *load_id)
{
    if (!kill_defer_enter_unforced()) {
        return -1;
    }
    const int idx = rust_model_find_id(name, load_id);
    kill_defer_exit_unforced();
    return idx;
}

/* The registry's id of the load at `idx`, 0 if there is none (or the caller
 * is being killed). */
static uint64_t preload_registry_id(int idx)
{
    RustModelInfo info;
    if (!kill_defer_enter_unforced()) {
        return 0;
    }
    const bool found = rust_model_get_info((uint32_t)idx, &info) == 0;
    kill_defer_exit_unforced();
    return found ? info.load_id : 0u;
}

/* A loaded model: by the name it was given (slm.model_load), or by path.
 * `key` is NULL if the name is too long for a path here; it can still be a
 * model's. */
static int preload_loaded(const char *name, const char *key)
{
    const int idx = preload_registry_find(name, NULL);
    return idx >= 0 || !key ? idx : preload_registry_find(key, NULL);
}

/* Load the file into `buf`. Returns the model's index, and its load id in
 * `load_id`, or an error, with the reason in `why`. */
static int preload_load_buf(const char *path, uint8_t *buf, size_t size, uint64_t *load_id,
                            char why[MODEL_LOAD_FAILURE_LEN])
{
    int bytes = vfs_read_path(path, (char *)buf, size, 0);
#if defined(ENABLE_BOOT_TESTS)
    preload_test_hold(MODEL_PRELOAD_HOLD_BUFFER);
    preload_test_hold(MODEL_PRELOAD_HOLD_STUCK);
#endif
    if (kill_defer_requested()) {
        strcpy(why, "its task was killed");
        return -1;
    }
    if (bytes <= 0) {
        strcpy(why, "the file could not be read");
        return -1;
    }
    int idx = rust_model_load_id(path, buf, (size_t)bytes, load_id);
    if (idx < 0) {
        rust_model_load_failure(buf, (size_t)bytes, why, MODEL_LOAD_FAILURE_LEN);
    }
    return idx;
}

static int preload_load(const char *key, uint64_t *load_id, char why[MODEL_LOAD_FAILURE_LEN])
{
    /* It may have been loaded since model_preload_start() looked. */
    int idx = preload_registry_find(key, load_id);
    if (idx >= 0) {
        return idx;
    }
    if (strcmp(key, BUILTIN_KEY) == 0) {
        idx = rust_model_load_builtin_mnist_id(load_id);
        if (idx < 0) {
            strcpy(why, "the built-in model did not load");
        }
        return idx;
    }

    struct vfs_entry_info finfo;
    if (vfs_stat_path(key, &finfo) != 0 || finfo.size == 0) {
        strcpy(why, "the file is gone or empty");
        return -1;
    }
    size_t pages = (finfo.size + 4095) / 4096;
    uint8_t *buf = (uint8_t *)pmm_alloc_pages(pages);
    if (!buf) {
        strcpy(why, "out of memory for the file");
        return -1;
    }
    idx = preload_load_buf(key, buf, finfo.size, load_id, why);
    pmm_free_pages(buf, pages);
    return idx;
}

static void preload_run(uint64_t ticket)
{
    char key[VFS_MAX_PATH];
    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    const struct preload_slot *s = preload_find_locked(ticket);
    if (!s) {
        spin_unlock_irqrestore(&preload_lock, flags);
        return;                 /* not reached: the slot is this task's */
    }
    memcpy(key, s->key, sizeof(key));
    spin_unlock_irqrestore(&preload_lock, flags);

#if defined(ENABLE_BOOT_TESTS)
    preload_test_hold(MODEL_PRELOAD_HOLD_LOAD);
#endif
    char why[MODEL_LOAD_FAILURE_LEN] = "";
    uint64_t load_id = 0;
    const int idx = preload_load(key, &load_id, why);
#if defined(ENABLE_BOOT_TESTS)
    preload_test_hold(MODEL_PRELOAD_HOLD_LOADED);
#endif
    preload_end(ticket, idx, load_id, why);     /* after it the slot may have a new task */
}

static void preload_task_entry(void *arg)
{
#if defined(ENABLE_BOOT_TESTS)
    preload_test_hold(MODEL_PRELOAD_HOLD_START);
#endif
    if (!kill_defer_enter_unforced()) {
        return;                 /* being killed: preload_reap_locked() ends it */
    }
    kill_defer_set_bound_ms(PRELOAD_KILL_BOUND_MS);
    preload_run((uint64_t)(uintptr_t)arg);
    kill_defer_exit_unforced();
}

/* What the slots and the registry know the model by: BUILTIN_KEY, or the
 * absolute path, whatever directory the caller is in. */
static int preload_key(const char *name, char key[VFS_MAX_PATH])
{
    if (strcmp(name, BUILTIN_KEY) == 0) {
        strcpy(key, BUILTIN_KEY);
        return 0;
    }
    return shell_resolve_path(name, key, VFS_MAX_PATH) < 0 ? -1 : 0;
}

/* Take a slot for `key`, or join the load of it in progress. */
static int preload_claim(const char *key, uint64_t *ticket, int *slot)
{
    int rc = MODEL_PRELOAD_STARTED;
    struct preload_slot *best = NULL;

    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    *ticket = preload_find_loading_locked(key);
    if (*ticket != 0) {
        spin_unlock_irqrestore(&preload_lock, flags);
        return MODEL_PRELOAD_JOINED;
    }
    /* A free slot (ticket 0) first, then the result kept longest. */
    for (int i = 0; i < MODEL_PRELOAD_MAX; i++) {
        struct preload_slot *s = &preload_slots[i];
        if (s->state != MODEL_PRELOAD_LOADING && (!best || s->ticket < best->ticket)) {
            best = s;
            *slot = i;
        }
    }
    if (best) {
        *ticket = ++preload_last_ticket;
        best->state = MODEL_PRELOAD_LOADING;
        best->result = -1;
        best->ticket = *ticket;
        best->owner = kill_defer_task_token();
        strcpy(best->key, key);         /* fits: preload_key() */
        best->why[0] = '\0';
    } else {
        rc = MODEL_PRELOAD_ERR_BUSY;
    }
    spin_unlock_irqrestore(&preload_lock, flags);
    return rc;
}

static void preload_give_to(int slot, const struct task *t)
{
    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    preload_slots[slot].owner = kill_defer_token_of(t);
    spin_unlock_irqrestore(&preload_lock, flags);
}

static int preload_start_section(const char *key, uint64_t *ticket)
{
    int slot = 0;
    int rc = preload_claim(key, ticket, &slot);
    if (rc != MODEL_PRELOAD_STARTED) {
        return rc;
    }
#if defined(ENABLE_BOOT_TESTS)
    preload_test_hold(MODEL_PRELOAD_HOLD_CLAIMED);
#endif

    char task_name[16];
    uart_snprintf(task_name, sizeof(task_name), "preload_%d", slot);
    struct task *t = task_create(task_name, preload_task_entry, (void *)(uintptr_t)*ticket);
    if (t) {
        preload_give_to(slot, t);       /* before the add: it may end at once */
        if (scheduler_add_task(t) == 0) {
            return MODEL_PRELOAD_STARTED;
        }
    }
    preload_end(*ticket, -1, 0u, "its task could not be started");
    if (t) {
        scheduler_terminate_task(t);
        task_destroy(t);
    }
    *ticket = 0;
    return MODEL_PRELOAD_ERR_TASK;
}

int model_preload_start(const char *name, uint64_t *ticket)
{
    char key[VFS_MAX_PATH];
    *ticket = 0;
    const bool is_path = preload_key(name, key) == 0;
    if (preload_loaded(name, is_path ? key : NULL) >= 0) {
        return MODEL_PRELOAD_LOADED;
    }
    if (!is_path) {
        return MODEL_PRELOAD_ERR_PATH;
    }
    struct vfs_entry_info finfo;
    if (strcmp(key, BUILTIN_KEY) != 0 && vfs_stat_path(key, &finfo) != 0) {
        return MODEL_PRELOAD_ERR_MISSING;
    }
    /* A kill of the caller waits, or it could leave a task that was created
     * and never queued. */
    if (!kill_defer_enter_unforced()) {
        return MODEL_PRELOAD_ERR_TASK;
    }
    int rc = preload_start_section(key, ticket);
    kill_defer_exit_unforced();
    return rc;
}

/* The index of the model that a finished load brought, if it is still there:
 * the model can have been unloaded and its index given to another one. */
static int preload_result(int idx, uint64_t load_id)
{
    return load_id != 0u && preload_registry_id(idx) == load_id ? idx : MODEL_PRELOAD_WAIT_REUSED;
}

static int preload_wait_until(uint64_t ticket, uint64_t deadline)
{
    for (;;) {
        irq_flags_t flags = spin_lock_irqsave(&preload_lock);
        const struct preload_slot *s = preload_find_locked(ticket);
        const enum model_preload_state state = s ? s->state : MODEL_PRELOAD_FREE;
        const int result = s ? s->result : -1;
        const uint64_t load_id = s ? s->load_id : 0u;
        spin_unlock_irqrestore(&preload_lock, flags);

        switch (state) {
        case MODEL_PRELOAD_DONE:
            return preload_result(result, load_id);
        case MODEL_PRELOAD_FAILED:
            return MODEL_PRELOAD_WAIT_FAILED;
        case MODEL_PRELOAD_FREE:
            return MODEL_PRELOAD_WAIT_REUSED;
        case MODEL_PRELOAD_LOADING:
            break;
        }
        if (slm_get_time_ns() >= deadline) {
            return MODEL_PRELOAD_WAIT_TIMEOUT;
        }
        /* Not yield(): that would keep a load of lower priority off this CPU. */
        task_sleep_ms(1);
    }
}

static uint64_t preload_deadline(uint32_t timeout_ms)
{
    return slm_get_time_ns() + (uint64_t)timeout_ms * 1000000ULL;
}

int model_preload_wait_ticket(uint64_t ticket, uint32_t timeout_ms)
{
    return preload_wait_until(ticket, preload_deadline(timeout_ms));
}

int model_preload_wait(const char *name, uint32_t timeout_ms)
{
    const uint64_t deadline = preload_deadline(timeout_ms);
    char key[VFS_MAX_PATH];
    if (preload_key(name, key) != 0) {      /* no preload can have this name */
        const int idx = preload_loaded(name, NULL);
        return idx >= 0 ? idx : MODEL_PRELOAD_WAIT_NONE;
    }
    for (;;) {
        irq_flags_t flags = spin_lock_irqsave(&preload_lock);
        const uint64_t ticket = preload_find_loading_locked(key);
        spin_unlock_irqrestore(&preload_lock, flags);
        if (ticket == 0) {
            const int idx = preload_loaded(name, key);
            return idx >= 0 ? idx : MODEL_PRELOAD_WAIT_NONE;
        }
        const int rc = preload_wait_until(ticket, deadline);
        if (rc != MODEL_PRELOAD_WAIT_REUSED) {
            return rc;
        }
        /* Over, and its result is gone: look again. */
    }
}

/* Load `key` in this task, or join the load of it in progress (`joined`). */
static int preload_load_or_join(const char *key, uint64_t deadline, bool *joined)
{
    *joined = false;
    if (!kill_defer_enter_unforced()) {
        return MODEL_PRELOAD_WAIT_FAILED;
    }
    kill_defer_set_bound_ms(PRELOAD_KILL_BOUND_MS);
    /* The slot is what keeps a preload from loading it at the same time. */
    uint64_t ticket;
    int slot;
    const int rc = preload_claim(key, &ticket, &slot);
    if (rc == MODEL_PRELOAD_STARTED) {
        preload_run(ticket);
    }
    kill_defer_exit_unforced();
    if (rc == MODEL_PRELOAD_ERR_BUSY) {
        return MODEL_PRELOAD_WAIT_BUSY;
    }
    *joined = rc == MODEL_PRELOAD_JOINED;
    return preload_wait_until(ticket, deadline);
}

int model_load_now(const char *name, uint32_t timeout_ms)
{
    const uint64_t deadline = preload_deadline(timeout_ms);
    char key[VFS_MAX_PATH];
    const bool is_path = preload_key(name, key) == 0;
    int idx = preload_loaded(name, is_path ? key : NULL);
    if (idx >= 0) {
        return idx;
    }
    if (!is_path) {
        return MODEL_PRELOAD_WAIT_FAILED;
    }
    bool joined;
    do {
        idx = preload_load_or_join(key, deadline, &joined);
        if (idx == MODEL_PRELOAD_WAIT_REUSED) {     /* its result was dropped already */
            idx = preload_loaded(name, key);
            if (idx < 0) {
                idx = MODEL_PRELOAD_WAIT_FAILED;
            }
        }
        /* Another's load that failed says nothing about one of its own: its
         * task may have been killed. */
        if (!joined || idx != MODEL_PRELOAD_WAIT_FAILED) {
            return idx;
        }
    } while (slm_get_time_ns() < deadline);
    return MODEL_PRELOAD_WAIT_TIMEOUT;
}

bool model_preload_get(int slot, struct model_preload_info *out)
{
    if (slot < 0 || slot >= MODEL_PRELOAD_MAX) {
        return false;
    }
    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    preload_reap_locked();
    const struct preload_slot *s = &preload_slots[slot];
    out->state = s->state;
    out->result = s->result;
    out->ticket = s->ticket;
    memcpy(out->name, s->key, sizeof(out->name));
    memcpy(out->why, s->why, sizeof(out->why));
    spin_unlock_irqrestore(&preload_lock, flags);
    return true;
}
