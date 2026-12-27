/*
 * model_preload.h - load an ONNX model in a background task (#64, #1869)
 *
 * MODEL_PRELOAD_MAX slots, each FREE, LOADING, DONE or FAILED:
 *
 *   FREE / DONE / FAILED --start--> LOADING --task--> DONE or FAILED
 *                                           --kill--> FAILED
 *
 * A slot is changed only under one lock. Each start gets a new ticket, which
 * names that load and no other: a slot in DONE or FAILED may be taken for
 * another model (the one started longest ago first), and a waiter that comes
 * with the old ticket is then told so instead of getting the other model.
 */

#ifndef MODEL_PRELOAD_H
#define MODEL_PRELOAD_H

#include <stdbool.h>
#include <stdint.h>
#include "slm_ffi.h"        /* MODEL_LOAD_FAILURE_LEN */
#include "vfs.h"            /* VFS_MAX_PATH */

#define MODEL_PRELOAD_MAX   4

enum model_preload_state {
    MODEL_PRELOAD_FREE = 0,
    MODEL_PRELOAD_LOADING,
    MODEL_PRELOAD_DONE,
    MODEL_PRELOAD_FAILED,
};

/* model_preload_start() results. */
#define MODEL_PRELOAD_STARTED       0
#define MODEL_PRELOAD_JOINED        1   /* it is loading already: that load's ticket */
#define MODEL_PRELOAD_LOADED        2   /* it is in the registry: no ticket */
#define MODEL_PRELOAD_ERR_BUSY     -1   /* every slot is loading */
#define MODEL_PRELOAD_ERR_PATH     -2   /* the path is too long */
#define MODEL_PRELOAD_ERR_MISSING  -3   /* no such file */
#define MODEL_PRELOAD_ERR_TASK     -4   /* no task could be started */

/* model_preload_wait*() results below 0; a model index otherwise. */
#define MODEL_PRELOAD_WAIT_NONE    -1   /* by name: not loading and not loaded */
#define MODEL_PRELOAD_WAIT_TIMEOUT -2   /* still loading */
#define MODEL_PRELOAD_WAIT_FAILED  -3   /* the load failed or was killed */
#define MODEL_PRELOAD_WAIT_REUSED  -4   /* by ticket: over, and its slot has another load
                                         * or its model was unloaded or swapped */
#define MODEL_PRELOAD_WAIT_BUSY    -5   /* model_load_now(): every slot is loading */

/* Start loading `name`: "mnist" is the built-in model, anything else a path,
 * relative to the session's directory; the registry gets the model under its
 * absolute path. `ticket` gets the load's ticket (never
 * 0) for STARTED and JOINED, else 0. Task context. */
int model_preload_start(const char *name, uint64_t *ticket);

/* Wait for the load `ticket` names. Sleeps between looks. Task context. */
int model_preload_wait_ticket(uint64_t ticket, uint32_t timeout_ms);

/* Wait for the load of `name` in progress, if there is one, else look for a
 * loaded model of that name or path. Never MODEL_PRELOAD_WAIT_REUSED. */
int model_preload_wait(const char *name, uint32_t timeout_ms);

/* The index of the model `name`, loaded by the calling task if it is neither
 * loaded nor loading. If it is loading, wait for that load instead of making a
 * second copy, and load it after all if that load fails or is killed within
 * `timeout_ms` (later: MODEL_PRELOAD_WAIT_TIMEOUT). Only a
 * model index, or MODEL_PRELOAD_WAIT_TIMEOUT, _FAILED or _BUSY. Task context. */
int model_load_now(const char *name, uint32_t timeout_ms);

struct model_preload_info {
    enum model_preload_state state;
    int result;                         /* model index, or the loader's error */
    uint64_t ticket;                    /* 0 if FREE */
    char name[VFS_MAX_PATH];
    char why[MODEL_LOAD_FAILURE_LEN];   /* FAILED: the reason */
};

/* A consistent copy of slot `slot`. False if there is no such slot. */
bool model_preload_get(int slot, struct model_preload_info *out);

#if defined(ENABLE_BOOT_TESTS)
/* Tests: hold every preload task at a point until this is set back to NONE. */
enum model_preload_hold {
    MODEL_PRELOAD_HOLD_NONE = 0,
    MODEL_PRELOAD_HOLD_CLAIMED,     /* the starter: slot taken, no task yet */
    MODEL_PRELOAD_HOLD_START,       /* before its kill-deferred section */
    MODEL_PRELOAD_HOLD_LOAD,        /* whoever loads: before its look at the registry */
    MODEL_PRELOAD_HOLD_LOADED,      /* the same: loaded, its ticket not ended yet */
    MODEL_PRELOAD_HOLD_BUFFER,    /* file read, buffer held; until a kill is asked */
    MODEL_PRELOAD_HOLD_STUCK,       /* the same, but deaf to a kill */
};
void model_preload_hold_for_test(enum model_preload_hold at);
/* How many tasks came to the hold since the last call above. */
uint32_t model_preload_held_for_test(void);
#endif

#endif /* MODEL_PRELOAD_H */
