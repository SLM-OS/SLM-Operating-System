/**
 * lua_slm.h - Lua Integration for SLM-OS
 *
 * Provides Lua scripting support with kernel API bindings.
 */

#ifndef LUA_SLM_H
#define LUA_SLM_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Forward declaration */
struct lua_State;
typedef struct lua_State lua_State;

/**
 * Initialize the Lua subsystem.
 * Must be called once before using Lua.
 */
void lua_slm_init(void);

/**
 * Create a new Lua state with SLM-OS bindings.
 * The default state exposes the concurrent-safe Lua surface.
 * Returns NULL on failure.
 */
lua_State *lua_slm_newstate(void);

/**
 * Create a new Lua state with the full admin/global-control bindings.
 * Intended for serialized bring-up / debug use, not concurrent REPLs.
 */
lua_State *lua_slm_newstate_admin(void);

/**
 * Close a Lua state and free resources.
 */
void lua_slm_close(lua_State *L);

/**
 * Around a shell command that runs `L`: a script started from a remote
 * session is ended once that session's client is gone, even if it catches
 * every error (#1695). `end`, or lua_slm_close(), must come before the
 * session's io is destroyed.
 */
void lua_slm_session_begin(lua_State *L);
void lua_slm_session_end(lua_State *L);

/** lua_slm_close() for the state of a session that is over: its finalizers
 * have to end too. */
void lua_slm_session_close(lua_State *L);

/** Drop every state that the killed task `token` (kill_defer_task_token())
 * made with lua_slm_newstate*(): slot, heap blocks, subscriptions. Runs no
 * finalizer. For a task's cleanup callback: never sleeps (#1578). */
void lua_slm_drop_task_states(uint64_t token);

/** Look for such sessions; net_poll() calls it (CPU 0). */
void lua_slm_poll_closed_sessions(void);

/**
 * Execute a Lua script from a string.
 * Returns 0 on success, non-zero on error.
 */
int lua_slm_dostring(lua_State *L, const char *script);

/**
 * Execute a Lua script from a file.
 * Returns 0 on success, non-zero on error.
 */
int lua_slm_dofile(lua_State *L, const char *filename);

/**
 * Run the Lua REPL (Read-Eval-Print Loop).
 * Blocks until user exits (Ctrl+D or 'exit').
 */
void lua_slm_repl(lua_State *L);

/**
 * Get the last error message from Lua.
 */
const char *lua_slm_geterror(lua_State *L);

/**
 * Register shell commands for Lua.
 */
void lua_shell_init(void);

/* The shared Lua heap (lua_stubs.c): realloc()/free() with an owner tag on
 * the block, and the release of every block one owner holds (killed Lua
 * tasks, #1555). */
#define LUA_HEAP_NO_OWNER 0u            /* malloc/realloc/calloc blocks */
void *lua_heap_realloc(void *ptr, size_t size, uint32_t owner);
size_t lua_heap_free_owner(uint32_t owner);

#if defined(ENABLE_BOOT_TESTS)
/* Lua-task resources in use (kernel/tests/test_lua_task_kill.c, #1555). */
struct lua_slm_usage {
    uint32_t task_ctxs;     /* slm.task_create contexts, of LUA_TASK_MAX_CTX */
    uint32_t state_slots;   /* lua_State slots (router mailbox ids) */
    uint32_t states;        /* live-state count that gates heap_reset() */
    uint32_t msg_subs;      /* slm.msg_subscribe entries, all states */
    uint32_t router_subs;   /* exact-topic router entries of Lua mailboxes */
    uint32_t heap_bytes;    /* allocated bytes in the shared Lua heap */
    uint32_t idle_releases; /* since boot: releases of a context not in use */
};
void lua_slm_usage_for_test(struct lua_slm_usage *u);
size_t lua_heap_used_for_test(void);
size_t lua_heap_fill_for_test(size_t size, uint32_t owner);
/* Called after each allocation that moved or created a block, before Lua
 * has stored the new pointer; NULL for none. */
extern void (*volatile lua_slm_alloc_hook_for_test)(void);
/* Called before each allocation of a new or larger block; true makes it fail
 * (#1696). NULL for none. */
extern bool (*volatile lua_slm_alloc_fail_for_test)(void);
/* Called before and after each free; `state_freed`: that was the lua_State
 * itself (#1695). NULL for none. */
extern void (*volatile lua_slm_free_hook_for_test)(bool state_freed);
/* Called before each protected call that Lua makes; NULL for none. */
extern void (*volatile lua_slm_pcall_hook_for_test)(void);
extern volatile uint32_t lua_slm_close_grace_ms_for_test;
extern volatile uint32_t lua_slm_close_limit_ms_for_test;
int lua_slm_session_watches_for_test(void);
#endif

/* ============================================================================
 * SLM-OS Lua API (available to scripts as 'slm' table)
 * ============================================================================
 *
 * System:
 *   slm.print(msg)                    - Print message to console
 *   slm.uptime()                      - Get system uptime in milliseconds
 *   slm.mem_stats()                   - Get memory statistics table
 *   slm.tasks()                       - Get list of tasks
 *   slm.sleep(ms)                     - Sleep for milliseconds
 *   slm.yield()                       - Yield CPU to scheduler
 *   slm.version()                     - Get SLM-OS version string
 *   slm.cpu_count()                   - Get number of CPUs
 *   slm.cpu_id()                      - Get current CPU ID
 *
 * Component management:
 *   slm.component_count()             - Number of registered components
 *   slm.component_list()              - List all components (array of tables)
 *   slm.component_find(name)          - Find component by name (index or nil)
 *   slm.component_run(name)           - Admin surface only
 *   slm.component_hot_swap(old, new)  - Admin surface only
 *
 * Model memory:
 *   slm.model_stats()                 - Pool stats {weights={...}, workspace={...}}
 *
 * Message subscriptions (#207):
 *   slm.msg_subscribe(topic, fn)      - Register callback, returns handle or nil
 *   slm.msg_unsubscribe(handle)       - Remove subscription, returns bool
 *   slm.msg_drain()                   - Manually dispatch pending callbacks;
 *                                       delivers nothing inside a callback
 *
 * Extended model:
 *   slm.model_list()                  - Array of loaded models
 *   slm.model_info(index)             - Detailed model info or nil
 *   slm.model_bench(index, iters)     - Run inference benchmark (prints to UART)
 *   slm.model_load(path [, name])     - Load ONNX from VFS (#209)
 *   slm.infer_stats()                 - Inference stats (count, min/max/last ns)
 *   slm.gpu_status()                  - GPU info {available, name, device, ...}
 *
 * Scheduler:
 *   slm.sched_policy()                - Current policy name
 *   slm.sched_stats()                 - {task_count, ready_count, ctx_switches, ticks}
 *   slm.sched_set_policy(name)        - Admin surface only
 *   slm.sched_policy_list()           - Array of {name, active}
 *   slm.ai_sched_stats()              - AI scheduler stats or nil
 *   slm.ai_sched_decision(task_id)    - {core, priority_adj, preempt, raw} or nil (#211)
 *   slm.task_migrate(id, cpu)         - Move task to CPU, returns bool (#210)
 *   slm.task_create(name, fn)         - Admin surface only (#208)
 *   slm.task_kill(id)                 - Admin surface only (#208)
 *   slm.task_set_priority(id, p)      - Admin surface only (#208)
 *   slm.task_pin(id, cpu)             - Admin surface only (#208)
 *
 * CPU / Memory:
 *   slm.cpu_info()                    - Per-CPU state
 *   slm.term_size()                   - Terminal size {cols, rows, term}
 *   slm.vmm_stats()                   - VMM stats (ARM64) or nil on x86-64
 *   slm.ipc_stats()                   - IPC stats
 *
 * Eviction (requires CONFIG_AI_EVICTION):
 *   slm.eviction_policy()             - Current policy name or nil
 *   slm.eviction_set_policy(name)     - Admin surface only
 *   slm.eviction_stats()              - Detailed stats table or nil
 *
 * Shell integration:
 *   slm.read_line()                   - Read one line from UART (blocks)
 *   slm.try_getc()                    - Read one char without blocking, nil if none
 *   slm.shell_exec(cmd)               - Admin surface only
 */

#endif /* LUA_SLM_H */
