/*
 * model_preload.c - load an ONNX model in a background task (#64, #1869).
 * See model_preload.h.
 *
 * What a preload task holds, and who gives it back when it is killed:
 *   - The loader's registry lock and memory: the load runs in a kill-deferred
 *     section (kill_defer.h), so a kill waits for its end.
 *   - The slot and the file buffer: the task's cleanup callback, which also
 *     covers a kill before the section and one that did not wait for its end.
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
    uint64_t ticket;                    /* 0: none */
    char name[VFS_MAX_PATH];            /* as given */
    char path[VFS_MAX_PATH];            /* resolved; "" for the built-in model */
    char why[MODEL_LOAD_FAILURE_LEN];
    void *buf;                          /* the task's file buffer */
    size_t buf_pages;
};

/* Everything below is under preload_lock. The cleanup callback takes it in
 * the run-queue reaper, so nothing under it may block or print. */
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

static struct preload_slot *preload_find_locked(uint64_t ticket)
{
    for (int i = 0; ticket != 0 && i < MODEL_PRELOAD_MAX; i++) {
        if (preload_slots[i].ticket == ticket) {
            return &preload_slots[i];
        }
    }
    return NULL;
}

static uint64_t preload_find_loading_locked(const char *path)
{
    for (int i = 0; i < MODEL_PRELOAD_MAX; i++) {
        if (preload_slots[i].state == MODEL_PRELOAD_LOADING &&
            strcmp(preload_slots[i].path, path) == 0) {
            return preload_slots[i].ticket;
        }
    }
    return 0;
}

/* End the load `ticket` names, if it has not ended: the first end counts.
 * Returns the buffer it still holds in *buf for the caller to free. */
static void preload_finish(uint64_t ticket, int result, const char *why, void **buf,
                           size_t *pages)
{
    *buf = NULL;
    *pages = 0;
    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    struct preload_slot *s = preload_find_locked(ticket);
    if (s && s->state == MODEL_PRELOAD_LOADING) {
        s->state = result >= 0 ? MODEL_PRELOAD_DONE : MODEL_PRELOAD_FAILED;
        s->result = result;
        strncpy(s->why, why, sizeof(s->why) - 1u);
        s->why[sizeof(s->why) - 1u] = '\0';
        *buf = s->buf;
        *pages = s->buf_pages;
        s->buf = NULL;
        s->buf_pages = 0;
    }
    spin_unlock_irqrestore(&preload_lock, flags);
}

static void preload_end(uint64_t ticket, int result, const char *why)
{
    void *buf;
    size_t pages;
    preload_finish(ticket, result, why, &buf, &pages);
    if (buf) {
        pmm_free_pages(buf, pages);
    }
}

/* The task's cleanup callback: runs in task_destroy() once the task is off
 * its CPU. After a normal end the load is over and this changes nothing,
 * also when the slot has another load by then: the ticket differs. */
static void preload_task_cleanup(void *arg)
{
    preload_end((uint64_t)(uintptr_t)arg, -1, "its task was killed");
}

static void preload_run(uint64_t ticket)
{
    char name[VFS_MAX_PATH];
    char path[VFS_MAX_PATH];
    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    struct preload_slot *s = preload_find_locked(ticket);
    if (!s) {
        spin_unlock_irqrestore(&preload_lock, flags);
        return;                 /* not reached: the slot is this task's */
    }
    memcpy(name, s->name, sizeof(name));
    memcpy(path, s->path, sizeof(path));
    spin_unlock_irqrestore(&preload_lock, flags);

    if (path[0] == '\0') {
        int idx = rust_model_load_builtin_mnist();
        preload_end(ticket, idx, idx < 0 ? "the built-in model did not load" : "");
        return;
    }

    struct vfs_entry_info finfo;
    if (vfs_stat_path(path, &finfo) != 0 || finfo.size == 0) {
        preload_end(ticket, -1, "the file is gone or empty");
        return;
    }
    size_t pages = (finfo.size + 4095) / 4096;
    uint8_t *buf = (uint8_t *)pmm_alloc_pages(pages);
    if (!buf) {
        preload_end(ticket, -1, "out of memory for the file");
        return;
    }
    /* From here on the slot owns the buffer: preload_end() frees it. */
    flags = spin_lock_irqsave(&preload_lock);
    s->buf = buf;
    s->buf_pages = pages;
    spin_unlock_irqrestore(&preload_lock, flags);

    int bytes = vfs_read_path(path, (char *)buf, finfo.size, 0);
#if defined(ENABLE_BOOT_TESTS)
    preload_test_hold(MODEL_PRELOAD_HOLD_BUFFER);
    preload_test_hold(MODEL_PRELOAD_HOLD_STUCK);
#endif
    if (kill_defer_requested()) {
        preload_end(ticket, -1, "its task was killed");
        return;
    }
    if (bytes <= 0) {
        preload_end(ticket, -1, "the file could not be read");
        return;
    }
    char why[MODEL_LOAD_FAILURE_LEN] = "";
    int idx = rust_model_load(name, buf, (size_t)bytes);
    if (idx < 0) {
        rust_model_load_failure(buf, (size_t)bytes, why, sizeof(why));
    }
    preload_end(ticket, idx, why);
}

static void preload_task_entry(void *arg)
{
#if defined(ENABLE_BOOT_TESTS)
    preload_test_hold(MODEL_PRELOAD_HOLD_START);
#endif
    if (!kill_defer_enter()) {
        return;                 /* being killed: the cleanup ends the load */
    }
    kill_defer_set_bound_ms(PRELOAD_KILL_BOUND_MS);
    preload_run((uint64_t)(uintptr_t)arg);
    kill_defer_exit();
}

/* `name` as the registry and the slots know it: "" for the built-in model,
 * else the absolute path. */
static int preload_resolve(const char *name, char path[VFS_MAX_PATH])
{
    if (strcmp(name, "mnist") == 0) {
        path[0] = '\0';
        return 0;
    }
    if (strlen(name) >= VFS_MAX_PATH || shell_resolve_path(name, path, VFS_MAX_PATH) < 0) {
        return -1;
    }
    return 0;
}

/* Take a slot for `path`, or join the load of it in progress. */
static int preload_claim(const char *name, const char *path, uint64_t *ticket, int *slot)
{
    int rc = MODEL_PRELOAD_STARTED;
    struct preload_slot *best = NULL;

    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    *ticket = preload_find_loading_locked(path);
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
        strcpy(best->name, name);       /* both checked by preload_resolve() */
        strcpy(best->path, path);
        best->why[0] = '\0';
    } else {
        rc = MODEL_PRELOAD_ERR_BUSY;
    }
    spin_unlock_irqrestore(&preload_lock, flags);
    return rc;
}

static void preload_unclaim(uint64_t ticket)
{
    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    struct preload_slot *s = preload_find_locked(ticket);
    if (s) {
        s->state = MODEL_PRELOAD_FREE;
        s->result = 0;
        s->ticket = 0;
    }
    spin_unlock_irqrestore(&preload_lock, flags);
}

static int preload_start_section(const char *name, const char *path, uint64_t *ticket)
{
    int slot = 0;
    int rc = preload_claim(name, path, ticket, &slot);
    if (rc != MODEL_PRELOAD_STARTED) {
        return rc;
    }
    /* Again, now that no other load of it can start: one may have ended since
     * the first look. */
    if (rust_model_find(name) >= 0) {
        preload_unclaim(*ticket);
        *ticket = 0;
        return MODEL_PRELOAD_LOADED;
    }

    char task_name[16];
    uart_snprintf(task_name, sizeof(task_name), "preload_%d", slot);
    struct task *t = task_create(task_name, preload_task_entry, (void *)(uintptr_t)*ticket);
    if (t) {
        task_set_cleanup(t, preload_task_cleanup, (void *)(uintptr_t)*ticket);
        if (scheduler_add_task(t) == 0) {
            return MODEL_PRELOAD_STARTED;
        }
    }
    preload_end(*ticket, -1, "its task could not be started");
    if (t) {
        scheduler_terminate_task(t);
        task_destroy(t);
    }
    *ticket = 0;
    return MODEL_PRELOAD_ERR_TASK;
}

int model_preload_start(const char *name, uint64_t *ticket)
{
    char path[VFS_MAX_PATH];
    *ticket = 0;
    if (preload_resolve(name, path) != 0) {
        return MODEL_PRELOAD_ERR_PATH;
    }
    if (rust_model_find(name) >= 0) {
        return MODEL_PRELOAD_LOADED;
    }
    struct vfs_entry_info finfo;
    if (path[0] != '\0' && vfs_stat_path(path, &finfo) != 0) {
        return MODEL_PRELOAD_ERR_MISSING;
    }
    /* A kill of the caller waits until the slot has a task that can release
     * it. */
    if (!kill_defer_enter()) {
        return MODEL_PRELOAD_ERR_TASK;
    }
    int rc = preload_start_section(name, path, ticket);
    kill_defer_exit();
    return rc;
}

static int preload_wait_until(uint64_t ticket, uint64_t deadline)
{
    for (;;) {
        irq_flags_t flags = spin_lock_irqsave(&preload_lock);
        const struct preload_slot *s = preload_find_locked(ticket);
        const enum model_preload_state state = s ? s->state : MODEL_PRELOAD_FREE;
        const int result = s ? s->result : -1;
        spin_unlock_irqrestore(&preload_lock, flags);

        switch (state) {
        case MODEL_PRELOAD_DONE:
            return result;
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
        yield();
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
    char path[VFS_MAX_PATH];
    const bool resolved = preload_resolve(name, path) == 0;
    for (;;) {
        uint64_t ticket = 0;
        if (resolved) {
            irq_flags_t flags = spin_lock_irqsave(&preload_lock);
            ticket = preload_find_loading_locked(path);
            spin_unlock_irqrestore(&preload_lock, flags);
        }
        if (ticket == 0) {
            const int idx = rust_model_find(name);
            return idx >= 0 ? idx : MODEL_PRELOAD_WAIT_NONE;
        }
        const int rc = preload_wait_until(ticket, deadline);
        if (rc != MODEL_PRELOAD_WAIT_REUSED) {
            return rc;
        }
        /* Over, and its result is gone: look again. */
    }
}

bool model_preload_get(int slot, struct model_preload_info *out)
{
    if (slot < 0 || slot >= MODEL_PRELOAD_MAX) {
        return false;
    }
    irq_flags_t flags = spin_lock_irqsave(&preload_lock);
    const struct preload_slot *s = &preload_slots[slot];
    out->state = s->state;
    out->result = s->result;
    out->ticket = s->ticket;
    memcpy(out->name, s->name, sizeof(out->name));
    memcpy(out->why, s->why, sizeof(out->why));
    spin_unlock_irqrestore(&preload_lock, flags);
    return true;
}
