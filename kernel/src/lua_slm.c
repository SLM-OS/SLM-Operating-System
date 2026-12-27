/**
 * lua_slm.c - Lua Integration for SLM-OS
 *
 * Provides Lua scripting support with kernel API bindings.
 * Creates the 'slm' table with functions to access kernel features.
 */

#include "lua_slm.h"
#include "build_info.h"
#include "camera.h"
#include "camrtc_capture.h" /* struct camrtc_capture_status */
#include "imx219.h"   /* imx219_set/get_runtime_gain, _exposure */
#include "debug.h"
#include "timer.h"
#include "pmm.h"
#include "sched.h"
#include "task.h"
#include "kill_defer.h"
#include "shell.h"
#include "shell_internal.h"
#include "shell_session.h"
#include "vfs.h"
#include "component.h"
#include "spinlock.h"
#include "inference_device.h"
#include "slm_ffi.h"
#include "sched_policy.h"
#include "ipc.h"
#include "smp.h"
#include "string.h"
#include "latency_hist.h"
#include "rate_ewma.h"
#include "gpu_consumer.h"
#include "admin_telemetry.h"
#include "model_engine.h"
#if defined(ENABLE_NETWORKING)
#include "shell_io_tcp.h"
#include "tcp_shell_server.h"
#include "tcp_telemetry_server.h"
#include "net.h"
#include "net_http.h"
#endif
#if !defined(PLATFORM_X86_64)
#include "vmm.h"
#endif
#if defined(CONFIG_AI_SCHEDULER)
#include "ai_types.h"   /* ai_sched_action, ai_decode_action — #211 review fix */
#include "runtime_model.h"
#endif

/* Lua headers - note: these may include stdio.h from newlib */
#include "../lib/lua/src/lua.h"
#include "../lib/lua/src/lauxlib.h"
#include "../lib/lua/src/lualib.h"
#include "../lib/lua/src/lstate.h"   /* hook fields: lua_session_mark (#1695) */
#include "../lib/lua/src/ldo.h"      /* luaD_pcall */

/* Router-side component slots reserved for Lua states. Native components use
 * 0..COMPONENT_MAX_COUNT-1; Lua states get a disjoint fixed pool above that.
 * Size covers the console session, all TCP sessions, and the Lua task pool. */
#define LUA_TASK_MAX_CTX 16
#define LUA_MSG_COMPONENT_BASE COMPONENT_MAX_COUNT
#define LUA_MSG_COMPONENT_CAP  (MAX_TCP_SHELL_SESSIONS + 1 + LUA_TASK_MAX_CTX)
#define LUA_MSG_COMPONENT_MAX  (LUA_MSG_COMPONENT_BASE + LUA_MSG_COMPONENT_CAP)

/* ============================================================================
 * SLM-OS Kernel Bindings
 * ============================================================================ */

/**
 * slm.print(msg) - Print message to console
 */
static int l_print(lua_State *L) {
    if (!L) return 0;
    int nargs = lua_gettop(L);
    for (int i = 1; i <= nargs; i++) {
        if (i > 1) shell_printf("\t");
        if (lua_isstring(L, i)) {
            shell_printf("%s", lua_tostring(L, i));
        } else if (lua_isnil(L, i)) {
            shell_printf("nil");
        } else if (lua_isboolean(L, i)) {
            shell_printf("%s", lua_toboolean(L, i) ? "true" : "false");
        } else if (lua_isnumber(L, i)) {
            lua_Number n = lua_tonumber(L, i);
            shell_printf("%d", (int)n);
        } else {
            shell_printf("%s: %p", luaL_typename(L, i), lua_topointer(L, i));
        }
    }
    shell_printf("\n");
    return 0;
}

/**
 * slm.uptime() - Get system uptime in milliseconds
 */
static int l_uptime(lua_State *L) {
    if (!L) return 0;
    uint64_t count = timer_get_count();
    uint64_t freq = timer_get_frequency();
    uint64_t ms = count / (freq / 1000);
    lua_pushinteger(L, (lua_Integer)ms);
    return 1;
}

/*
 * slm.uptime_us() — microsecond resolution uptime.
 *
 * Pi 5's CNTPCT runs at ~54 MHz (18.5 ns per tick), giving real sub-
 * microsecond precision. Use this for benchmarks that measure work
 * shorter than a millisecond — e.g., slm.hailo.infer on a Hailo-8L
 * classifier that completes in ~0.5 ms native. slm.uptime() buckets
 * such samples into 0/1/2 ms quantized garbage.
 *
 * Returned as a Lua integer (signed 64-bit in Lua 5.4). 64-bit us
 * rolls over after ~292 thousand years — no wrap to worry about.
 */
static int l_uptime_us(lua_State *L) {
    if (!L) return 0;
    uint64_t count = timer_get_count();
    uint64_t freq = timer_get_frequency();
    /* us = count * 1e6 / freq. Compute in 64-bit to keep precision
     * for high-frequency counters. (count * 1000000) fits uint64 for
     * any realistic freq (54 MHz → ~342 years before overflow). */
    uint64_t us = (count * 1000000ULL) / freq;
    lua_pushinteger(L, (lua_Integer)us);
    return 1;
}

/**
 * slm.mem_stats() - Get memory statistics
 * Returns table: {total_kb, free_kb, used_kb}
 */
static int l_mem_stats(lua_State *L) {
    if (!L) return 0;
    size_t total_pages = pmm_get_total_pages();
    size_t free_pages = pmm_get_free_pages();
    size_t used_pages = total_pages - free_pages;

    lua_createtable(L, 0, 3);

    lua_pushinteger(L, (lua_Integer)(total_pages * 4));
    lua_setfield(L, -2, "total_kb");

    lua_pushinteger(L, (lua_Integer)(free_pages * 4));
    lua_setfield(L, -2, "free_kb");

    lua_pushinteger(L, (lua_Integer)(used_pages * 4));
    lua_setfield(L, -2, "used_kb");

    return 1;
}

/**
 * slm.tasks() - Get list of tasks
 * Returns array of tables: {{id, name, state, cpu}, ...}
 */
static int l_tasks(lua_State *L) {
    if (!L) return 0;
    lua_newtable(L);

    int idx = 1;
    for (int i = 0; i < MAX_TASKS; i++) {
        /* Iterate slots, not task IDs — IDs come from a monotonic
         * counter and can exceed MAX_TASKS (#321). */
        struct task *t = task_slot((uint32_t)i);
        if (t == NULL || t->id == 0 || t->state == TASK_TERMINATED) continue;

        lua_newtable(L);

        lua_pushinteger(L, t->id);
        lua_setfield(L, -2, "id");

        lua_pushstring(L, t->name);
        lua_setfield(L, -2, "name");

        const char *state_str;
        switch (t->state) {
            case TASK_READY: state_str = "ready"; break;
            case TASK_RUNNING: state_str = "running"; break;
            case TASK_BLOCKED: state_str = "blocked"; break;
            case TASK_TERMINATED: state_str = "terminated"; break;
            default: state_str = "unknown"; break;
        }
        lua_pushstring(L, state_str);
        lua_setfield(L, -2, "state");

        lua_pushinteger(L, t->assigned_cpu);
        lua_setfield(L, -2, "cpu");

        lua_pushinteger(L, t->priority);
        lua_setfield(L, -2, "priority");

        lua_rawseti(L, -2, idx++);
    }

    return 1;
}

/* Defined with the state management at the end of the file. */
struct lua_task_ctx;
static lua_State *lua_slm_newstate_mode(bool admin, struct lua_task_ctx *ctx);
static const char *lua_error_text(lua_State *L);

/* Forward-declared: defined alongside the msg_subscribe machinery
 * further down the file (#207). */
static void lua_msg_drain(lua_State *L);

/**
 * slm.sleep(ms) - Sleep the calling Lua task for milliseconds (#319)
 *
 * Delegates to the scheduler-blocking task_sleep_ms primitive. Unlike
 * the earlier busy-wait, the task leaves the run queue entirely and
 * another ready task (or the idle task) runs until our deadline.
 *
 * msg_subscribe callbacks are drained immediately before and after
 * the sleep so any pending subscriber fires. A message published
 * mid-sleep will fire when sleep() returns (worst-case latency:
 * `ms`). Scripts that need tighter subscriber responsiveness should
 * yield more often instead of a single long sleep. Called from a
 * callback, slm.sleep only sleeps and drains nothing (#1697).
 *
 * In a remote session it raises "session closed" once the client is gone,
 * at most SHELL_SLEEP_SLICE_MS after that (#1695).
 */
static int l_sleep(lua_State *L) {
    if (!L) return 0;
    lua_Integer ms = luaL_checkinteger(L, 1);
    if (ms > 0) {
        lua_msg_drain(L);
        if (!shell_session_sleep_ms((uint32_t)ms)) {
            return luaL_error(L, "session closed");
        }
        lua_msg_drain(L);
    }
    return 0;
}

/**
 * slm.yield() - Yield CPU to scheduler
 *
 * Also drains any pending msg_subscribe callbacks (#207) so scripts that
 * yield periodically see subscriber dispatches without calling
 * slm.msg_drain() explicitly.
 */
static int l_yield(lua_State *L) {
    if (!L) return 0;
    yield();
    lua_msg_drain(L);
    return 0;
}

/**
 * slm.version() - Get SLM-OS version string
 */
static int l_version(lua_State *L) {
    if (!L) return 0;
    lua_pushstring(L, "SLM-OS " SLMOS_VERSION);
    return 1;
}

/**
 * slm.cpu_count() - Get number of online CPUs (#312)
 *
 * Returns the runtime CPU count from kernel/sched/smp.c, not the
 * compile-time MAX_CPUS ceiling. MAX_CPUS reported 8 on Pi 5 (4 cores)
 * because it is an array sizing constant, not a live count.
 */
static int l_cpu_count(lua_State *L) {
    if (!L) return 0;
    lua_pushinteger(L, (lua_Integer)cpu_count);
    return 1;
}

/**
 * slm.cpu_id() - Get current CPU's logical ID (#313)
 *
 * Delegates to the canonical cpu_id() from smp.h, which uses
 * cpu_logical_id(mpidr) to look up the logical index in the
 * platform-specific MPIDR map. Inline-asm'ing (mpidr & 0xFF)
 * previously returned Aff0, which is always 0 on Pi 5 (BCM2712
 * encodes the core ID in Aff1) and wrong on Jetson's dual-cluster
 * MPIDR layout.
 */
static int l_cpu_id(lua_State *L) {
    if (!L) return 0;
    lua_pushinteger(L, (lua_Integer)cpu_id());
    return 1;
}

/* ============================================================================
 * Component Management Bindings
 * ============================================================================ */

/**
 * slm.component_count() - Get number of registered components
 */
static int l_component_count(lua_State *L) {
    if (!L) return 0;
    lua_pushinteger(L, (lua_Integer)component_count());
    return 1;
}

/**
 * slm.component_list() - Get list of all components
 * Returns array of tables: {{name, version, type, priority, state, task_id}, ...}
 */
static int l_component_list(lua_State *L) {
    if (!L) return 0;
    uint32_t count = component_count();
    lua_createtable(L, (int)count, 0);

    int idx = 1;
    for (uint32_t i = 0; i < COMPONENT_MAX_COUNT; i++) {
        component_info_t info;
        if (component_get_info(i, &info) != 0) {
            continue;
        }

        lua_createtable(L, 0, 7);

        lua_pushstring(L, (const char *)info.name);
        lua_setfield(L, -2, "name");

        lua_pushstring(L, (const char *)info.version);
        lua_setfield(L, -2, "version");

        lua_pushstring(L, component_type_name((component_type_t)info.component_type));
        lua_setfield(L, -2, "type");

        lua_pushinteger(L, info.priority);
        lua_setfield(L, -2, "priority");

        lua_pushstring(L, component_state_name((component_state_t)info.state));
        lua_setfield(L, -2, "state");

        lua_pushinteger(L, info.task_id);
        lua_setfield(L, -2, "task_id");

        lua_pushinteger(L, (lua_Integer)i);
        lua_setfield(L, -2, "index");

        lua_rawseti(L, -2, idx++);
    }

    return 1;
}

/**
 * slm.component_find(name) - Find component by name
 * Returns index or nil if not found
 */
static int l_component_find(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);
    int idx = component_find(name);
    if (idx < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, idx);
    }
    return 1;
}

/**
 * slm.component_run(name) - Run a built-in component
 * Returns index or nil on failure
 */
static int l_component_run(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);
    int idx = component_run(name);
    if (idx < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, idx);
    }
    return 1;
}

/**
 * slm.component_hot_swap(old_name, new_name) - Hot-swap a component
 * Returns new index or nil on failure
 */
static int l_component_hot_swap(lua_State *L) {
    if (!L) return 0;
    const char *old_name = luaL_checkstring(L, 1);
    const char *new_name = luaL_checkstring(L, 2);
    int idx = component_hot_swap(old_name, new_name);
    if (idx < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, idx);
    }
    return 1;
}

/**
 * slm.component_hot_swap_stateful(old_name, new_name) - Stateful hot-swap
 * Exports state from old component, transfers to new.
 * Currently supports sensor_monitor (transfers alert count).
 * Returns new index or nil on failure.
 */
/* Export function registry for stateful hot-swap.
 * Components register their export callback here. */
struct state_export_entry {
    const char *name;
    component_state_export_fn fn;
};

extern int sensor_monitor_export_state(uint8_t *buf, uint32_t max_size);

static const struct state_export_entry export_registry[] = {
    { "sensor_monitor", sensor_monitor_export_state },
    { NULL, NULL }
};

static component_state_export_fn find_export_fn(const char *name)
{
    for (int i = 0; export_registry[i].name; i++) {
        const char *a = name;
        const char *b = export_registry[i].name;
        while (*a && *b && *a == *b) { a++; b++; }
        if (*a == '\0' && *b == '\0') return export_registry[i].fn;
    }
    return NULL;
}

static int l_component_hot_swap_stateful(lua_State *L) {
    if (!L) return 0;
    const char *old_name = luaL_checkstring(L, 1);
    const char *new_name = luaL_checkstring(L, 2);

    component_state_export_fn export_fn = find_export_fn(old_name);

    int idx = component_hot_swap_stateful(old_name, new_name, export_fn);
    if (idx < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, idx);
    }
    return 1;
}

/* ============================================================================
 * Model Memory Bindings
 * ============================================================================ */

/**
 * slm.model_stats() - Get model memory pool statistics
 * Returns table: {weights={...}, workspace={...}}
 */
static int l_model_stats(lua_State *L) {
    if (!L) return 0;
    RustPoolStats w = rust_weight_pool_stats();
    RustPoolStats ws = rust_workspace_pool_stats();

    lua_createtable(L, 0, 2);

    /* weights sub-table */
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, (lua_Integer)w.total_blocks);
    lua_setfield(L, -2, "total_blocks");
    lua_pushinteger(L, (lua_Integer)w.free_blocks);
    lua_setfield(L, -2, "free_blocks");
    lua_pushinteger(L, (lua_Integer)w.allocated_blocks);
    lua_setfield(L, -2, "allocated_blocks");
    lua_pushinteger(L, (lua_Integer)w.shared_blocks);
    lua_setfield(L, -2, "shared_blocks");
    lua_pushinteger(L, (lua_Integer)w.peak_usage);
    lua_setfield(L, -2, "peak_usage");
    lua_setfield(L, -2, "weights");

    /* workspace sub-table */
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, (lua_Integer)ws.total_blocks);
    lua_setfield(L, -2, "total_blocks");
    lua_pushinteger(L, (lua_Integer)ws.free_blocks);
    lua_setfield(L, -2, "free_blocks");
    lua_pushinteger(L, (lua_Integer)ws.allocated_blocks);
    lua_setfield(L, -2, "allocated_blocks");
    lua_pushinteger(L, (lua_Integer)ws.shared_blocks);
    lua_setfield(L, -2, "shared_blocks");
    lua_pushinteger(L, (lua_Integer)ws.peak_usage);
    lua_setfield(L, -2, "peak_usage");
    lua_setfield(L, -2, "workspace");

    return 1;
}

/* ============================================================================
 * Model Inference Bindings
 * ============================================================================ */

/**
 * slm.model_infer(index) - Run inference on a loaded model
 * Returns predicted class (integer) or -1 on error
 */
static int l_model_infer(lua_State *L) {
    if (!L) return 0;
    int idx = (int)luaL_checkinteger(L, 1);
    uint64_t t0 = slm_get_time_ns();
    int result = rust_infer_classify((uint32_t)idx);
    uint64_t t1 = slm_get_time_ns();
    admin_telemetry_record_inference(t1 > t0 ? t1 - t0 : 0u, result >= 0);
    lua_pushinteger(L, result);
    return 1;
}

/**
 * slm.model_infer_bytes(index, bytes) - Run inference on a loaded
 * model with caller-supplied input bytes.
 *
 * `bytes` is a Lua string of fp32 values (little-endian). For MNIST
 * pass 1×1×28×28 = 784 floats = 3,136 bytes. The byte length must be
 * a multiple of 4. Internally calls `rust_infer`, which routes through
 * `engine::run_inference`; on Jetson with the v6 GPU handoff present
 * the MNIST graph short-circuits through the GPU fastpath.
 *
 * Returns two values on success: a string of fp32 logits bytes (size
 * = output_count × 4) and the argmax index. On failure returns nil +
 * a negative error code:
 *   -1 = bytes empty or length not a multiple of 4
 *   -2 = bytes longer than 32 KB
 *   -3 = page allocation failed
 *   <0 from rust_infer = inference engine error
 */
static int l_model_infer_bytes(lua_State *L) {
    if (!L) return 0;
    int idx = (int)luaL_checkinteger(L, 1);
    size_t blen = 0;
    const char *bytes = luaL_checklstring(L, 2, &blen);

    if (blen == 0 || (blen % 4u) != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, -1);
        return 2;
    }
    /* Same 32 KB cap as model_infer_file. PMM allocation tops out at
     * 8 pages with this cap; keeps the call from accidentally pinning
     * megabytes if the caller passes a huge string. */
    if (blen > 32u * 1024u) {
        lua_pushnil(L);
        lua_pushinteger(L, -2);
        return 2;
    }

    /* Lua strings have no alignment guarantee beyond `char`. The CPU
     * fallback inside engine::run_inference dereferences the input
     * as fp32 via NEON loads — under SCTLR.A=1 an unaligned f32 load
     * would fault. Copy into a page-aligned PMM buffer so rust_infer
     * (and the engine's downstream ops) sees a 4-byte-aligned input.
     * pmm_alloc_pages returns 4096-byte-aligned memory, which trivially
     * satisfies fp32 alignment. */
    size_t pages = (blen + 4095u) / 4096u;
    uint8_t *buf = (uint8_t *)pmm_alloc_pages(pages);
    if (!buf) {
        lua_pushnil(L);
        lua_pushinteger(L, -3);
        return 2;
    }
    __builtin_memcpy(buf, bytes, blen);

    /* Stack-allocated 64-fp32 output buffer. Matches CLASSIFY_OUTPUT
     * in rust_infer_classify; 256 bytes is well under any reasonable
     * shell-task stack budget. */
    uint8_t output[64 * 4] __attribute__((aligned(4)));
    __builtin_memset(output, 0, sizeof(output));

    uint64_t t0 = slm_get_time_ns();
    int n = rust_infer((uint32_t)idx,
                       (const float *)buf,
                       blen / 4u,
                       (float *)output,
                       64u);
    uint64_t t1 = slm_get_time_ns();
    admin_telemetry_record_inference(t1 > t0 ? t1 - t0 : 0u, n >= 0);
    pmm_free_pages(buf, pages);

    if (n < 0) {
        lua_pushnil(L);
        lua_pushinteger(L, n);
        return 2;
    }

    int argmax = slm_fp32_argmax(output, (uint32_t)n);
    lua_pushlstring(L, (const char *)output, (size_t)n * 4u);
    lua_pushinteger(L, argmax);
    return 2;
}

/**
 * slm.model_infer_file(index, path) - Convenience wrapper around
 * model_infer_bytes that reads the input from VFS first.
 *
 * `path` should point at a file containing little-endian fp32 values
 * matching the model's input shape. For MNIST that's 3,136 bytes
 * (784 floats). Files are bounded at 32 KB so the bump-allocated
 * staging buffer doesn't pressure PMM.
 *
 * Returns the same (logits_string, argmax) tuple as model_infer_bytes.
 * On failure returns nil + negative rc:
 *   -1 = stat failed / not a regular file / empty
 *   -2 = file size not a multiple of 4 or > 32 KB
 *   -3 = page allocation failed
 *   -4 = read returned short
 *   <0 from rust_infer = inference engine error
 */
static int l_model_infer_file(lua_State *L) {
    if (!L) return 0;
    int idx = (int)luaL_checkinteger(L, 1);
    const char *path = luaL_checkstring(L, 2);

    struct vfs_entry_info info;
    if (vfs_stat_path(path, &info) != 0 || info.type != 0 || info.size == 0) {
        lua_pushnil(L);
        lua_pushinteger(L, -1);
        return 2;
    }
    if ((info.size % 4u) != 0 || info.size > 32u * 1024u) {
        lua_pushnil(L);
        lua_pushinteger(L, -2);
        return 2;
    }

    size_t pages = (info.size + 4095u) / 4096u;
    uint8_t *buf = (uint8_t *)pmm_alloc_pages(pages);
    if (!buf) {
        lua_pushnil(L);
        lua_pushinteger(L, -3);
        return 2;
    }

    int rd = vfs_read_path(path, (char *)buf, info.size, 0);
    if (rd != (int)info.size) {
        pmm_free_pages(buf, pages);
        lua_pushnil(L);
        lua_pushinteger(L, -4);
        return 2;
    }

    uint8_t output[64 * 4] __attribute__((aligned(4)));
    __builtin_memset(output, 0, sizeof(output));

    uint64_t t0 = slm_get_time_ns();
    int n = rust_infer((uint32_t)idx,
                       (const float *)buf,
                       info.size / 4u,
                       (float *)output,
                       64u);
    uint64_t t1 = slm_get_time_ns();
    admin_telemetry_record_inference(t1 > t0 ? t1 - t0 : 0u, n >= 0);
    pmm_free_pages(buf, pages);

    if (n < 0) {
        lua_pushnil(L);
        lua_pushinteger(L, n);
        return 2;
    }

    int argmax = slm_fp32_argmax(output, (uint32_t)n);
    lua_pushlstring(L, (const char *)output, (size_t)n * 4u);
    lua_pushinteger(L, argmax);
    return 2;
}

/**
 * slm.model_find(name) - Find a model by name
 * Returns model index or -1 if not found
 */
static int l_model_find(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);
    int idx = rust_model_find(name);
    lua_pushinteger(L, idx);
    return 1;
}

/**
 * slm.model_load_mnist() - Load the built-in MNIST model
 * Returns model index or -1 on failure
 */
static int l_model_load_mnist(lua_State *L) {
    if (!L) return 0;
    int idx = rust_model_load_builtin_mnist();
    lua_pushinteger(L, idx);
    return 1;
}

/**
 * slm.gpu_run_mnist() - Dispatch the MNIST inference pipeline on
 * the Jetson GA10B GPU. Requires the MNIST handoff the GPU cold
 * bring-up installs after a UEFI-direct boot.
 *
 * Returns two values on success: a 40-byte string holding the 10
 * fp32 logits (little-endian) and the argmax index (0..9, the
 * predicted digit class). On failure returns nil + a negative
 * error code.
 *
 * Float values are returned as raw bytes because the kernel target
 * compiles with -mgeneral-regs-only (no fp32 in C). Decode in Lua:
 *
 *   local bytes, argmax = slm.gpu_run_mnist()
 *   for i = 0, 9 do
 *       local f = string.unpack("<f", bytes, 1 + i*4)
 *       print(string.format("logits[%d] = %.4f", i, f))
 *   end
 *
 * `string.unpack` lives in liblua (compiled with FP) so the
 * conversion happens in library code, not in the kernel C
 * compilation unit.
 */
static int l_gpu_run_mnist(lua_State *L) {
    if (!L) return 0;
    uint8_t logits_bytes[40];
    int rc = slm_gpu_run_mnist(logits_bytes);
    if (rc < 0) {
        lua_pushnil(L);
        lua_pushinteger(L, rc);
        return 2;
    }
    int argmax = slm_fp32_argmax(logits_bytes, 10u);
    lua_pushlstring(L, (const char *)logits_bytes, sizeof(logits_bytes));
    lua_pushinteger(L, argmax);
    return 2;
}

/**
 * slm.gpu_set_mnist_input(bytes) - Swap the GPU's MNIST input buffer
 * at runtime, ahead of the next slm.gpu_run_mnist() call.
 *
 * `bytes` is a Lua string of fp32 bit patterns (little-endian) — for
 * MNIST that's 1×1×28×28 = 784 floats = 3,136 bytes. The kernel
 * memcpys + cache-cleans into the handoff's input buffer.
 *
 * Typical Lua flow:
 *
 *   local digit_bytes = read_file_as_bytes("/mnt/files/digit_5.bin")
 *   slm.gpu_set_mnist_input(digit_bytes)
 *   local logits, argmax = slm.gpu_run_mnist()
 *   print(string.format("predicted: %d", argmax))
 *
 * Returns 0 on success or a negative error code on failure
 * (-1 = no input buffer or dispatch breaker open, -2 = bytes too long,
 * -3 = bad arg, -21 = GPU channel down, -22 = no MNIST pipeline).
 */
static int l_gpu_set_mnist_input(lua_State *L) {
    if (!L) return 0;
    size_t len = 0;
    const char *bytes = luaL_checklstring(L, 1, &len);
    int rc = slm_gpu_set_mnist_input(bytes, len);
    lua_pushinteger(L, rc);
    return 1;
}

/**
 * slm.gpu_set_mnist_input_fill(value_bits, n_floats) - Splat the
 * GPU's MNIST input buffer with `n_floats` copies of the fp32 bit
 * pattern `value_bits`. Designed for hardware bring-up demos where
 * sending 3 KB of explicit fp32 bytes through the serial console
 * is unreliable (NULs and long runs of repeated bytes get
 * corrupted on the test bench).
 *
 * Both args are integers (Lua doesn't have unsigned types, but the
 * binding bottoms out in uint32_t — pass the bit pattern as a
 * decimal or hex literal).
 *
 *   slm.gpu_set_mnist_input_fill(0x3F800000, 784)  -- all +1.0f
 *   slm.gpu_set_mnist_input_fill(0xBF800000, 784)  -- all -1.0f
 *   slm.gpu_set_mnist_input_fill(0, 784)            -- all  0.0f
 *
 * Returns 0 on success or a negative error code on failure.
 */
static int l_gpu_set_mnist_input_fill(lua_State *L) {
    if (!L) return 0;
    /* Lua integers are signed 64-bit. Narrow to uint32_t via C's
     * well-defined modular truncation — this preserves the bit
     * pattern of fp32 literals like 0xBF800000 that Lua sees as
     * positive 64-bit integers. */
    uint32_t value_bits = (uint32_t)luaL_checkinteger(L, 1);
    uint32_t n_floats   = (uint32_t)luaL_checkinteger(L, 2);
    int rc = slm_gpu_set_mnist_input_fill(value_bits, n_floats);
    lua_pushinteger(L, rc);
    return 1;
}

/**
 * slm.model_pin(index) - Pin a model to prevent LRU eviction
 * Returns 0 on success, -1 on error
 */
static int l_model_pin(lua_State *L) {
    if (!L) return 0;
    int idx = (int)luaL_checkinteger(L, 1);
    lua_pushinteger(L, rust_model_pin((uint32_t)idx));
    return 1;
}

/**
 * slm.model_unpin(index) - Unpin a model (allow LRU eviction)
 * Returns 0 on success, -1 on error
 */
static int l_model_unpin(lua_State *L) {
    if (!L) return 0;
    int idx = (int)luaL_checkinteger(L, 1);
    lua_pushinteger(L, rust_model_unpin((uint32_t)idx));
    return 1;
}

/**
 * slm.model_preload(name) - Preload a model in a background task (#64)
 * As the shell's `model preload`: "mnist" is the built-in model, anything else
 * a path.
 * Returns 0 on success (loading or loaded), -1 on error.
 */
static int l_model_preload(lua_State *L) {
    if (!L) return 0;
    lua_pushinteger(L, model_preload_cmd(luaL_checkstring(L, 1)));
    return 1;
}

/**
 * slm.model_preload_wait(name [, timeout_ms]) - Wait for async preload (#64)
 * Returns model index (>=0) on success, negative on error/timeout.
 */
static int l_model_preload_wait(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);
    uint32_t timeout = 5000;
    if (lua_gettop(L) >= 2) {
        timeout = (uint32_t)luaL_checkinteger(L, 2);
    }
    extern int model_preload_wait(const char *name, uint32_t timeout_ms);
    int rc = model_preload_wait(name, timeout);
    lua_pushinteger(L, rc);
    return 1;
}

/* ============================================================================
 * Message Router Bindings
 * ============================================================================ */

/**
 * slm.msg_publish(topic, data) - Publish a message to a topic
 * Returns number of subscribers that received the message
 */
/* A state subscribed to the topic it publishes on drains its mailbox only
 * after this returns: msg_router_publish_from doesn't wait the ack timeout
 * on itself. */
static int lua_state_component_idx(lua_State *L);

static int l_msg_publish(lua_State *L) {
    if (!L) return 0;
    const char *topic = luaL_checkstring(L, 1);
    const char *data = luaL_checkstring(L, 2);
    int delivered = msg_router_publish_from(lua_state_component_idx(L),
                                            (const uint8_t *)topic,
                                            (const uint8_t *)data, 0);
    lua_pushinteger(L, delivered);
    return 1;
}

/**
 * slm.msg_publish_priority(topic, data, priority) - Publish with priority
 * priority: 0 = normal, higher = more urgent
 * Returns number of subscribers that received the message
 */
static int l_msg_publish_priority(lua_State *L) {
    if (!L) return 0;
    const char *topic = luaL_checkstring(L, 1);
    const char *data = luaL_checkstring(L, 2);
    int prio = (int)luaL_checkinteger(L, 3);
    if (prio < 0) prio = 0;
    if (prio > 255) prio = 255;
    int delivered = msg_router_publish_from(lua_state_component_idx(L),
        (const uint8_t *)topic, (const uint8_t *)data, (uint8_t)prio);
    lua_pushinteger(L, delivered);
    return 1;
}

/* ============================================================================
 * Lua Message Subscriptions (#207)
 * ============================================================================
 *
 * Lua scripts register callbacks against msg_router topics; messages are
 * dispatched on the shell task's stack at yield / sleep / read_line. The
 * callbacks are not truly concurrent — option (1) from the issue — but
 * match the existing single-threaded Lua model. Each lua_State gets its
 * own router mailbox component_idx so concurrent shells / Lua tasks do
 * not fight over a shared ack path.
 */
_Static_assert(LUA_MSG_COMPONENT_BASE >= COMPONENT_MAX_COUNT,
               "Lua component slots must not overlap native components");
_Static_assert(LUA_MSG_COMPONENT_MAX <= 64,
               "grow msg_router MAX_COMPONENTS before increasing Lua state slots");

/* Maximum concurrent Lua subscriptions across all active lua_States.
 * Subscriptions are lightweight (one Lua registry slot + ~20 bytes) so
 * the cap is mostly a sanity ceiling. */
#define LUA_MSG_MAX_SUBS 32

/* Topic buffer in the router — keep in sync with TOPIC_NAME_LEN in
 * runtime/src/msg_router.rs. */
#define LUA_MSG_TOPIC_LEN 16

extern const char *msg_router_receive(int component_idx, char *topic_out);
extern void msg_router_ack(int component_idx);
extern int msg_router_subscribe(const uint8_t *topic_name, int component_idx);
extern void msg_router_unsubscribe_all(int component_idx);

struct lua_msg_sub {
    int handle;                         /* Caller-visible id (1, 2, ...) */
    int ref;                            /* luaL_ref slot for the callback */
    lua_State *L;                       /* State owning ref (for cleanup) */
    int component_idx;                  /* Router mailbox for this lua_State */
    char pattern[LUA_MSG_TOPIC_LEN];    /* Subscribed topic or wildcard */
    uint8_t wildcard;                   /* 1 if pattern ends in '/*' */
    uint8_t prefix_len;                 /* Pattern length excl. trailing '*' */
    uint8_t active;
};

static struct lua_msg_sub lua_msg_subs[LUA_MSG_MAX_SUBS];
static int lua_msg_next_handle = 1;
static DEFINE_SPINLOCK(lua_msg_subs_lock);

struct lua_state_slot {
    lua_State *L;
    int component_idx;
    uint8_t active;
    uint8_t warn_on;                    /* lua_slm_warn: warn("@on") */
    uint8_t warn_cont;                  /* lua_slm_warn: inside a message */
    uint8_t draining;                   /* lua_msg_drain is running (#1697) */
    uint8_t closing;                    /* lua_slm_close is running (#1695) */
    struct lua_task_ctx *ctx;           /* Lua task owning the state, or NULL */
    uint64_t owner;                     /* the task that made it, as a token */
    /* The task that runs this state for a remote session, or NULL (#1695),
     * and that session's io, or NULL once the session is over. Written under
     * lua_state_slots_lock. lua_slm_drop_task_states() clears both for a
     * killed session task before it frees the state's memory. */
    const struct task *session_task;
    struct shell_io *session_io;
    uint64_t closed_at;                 /* session seen closed; 0 = it is open */
};

static struct lua_state_slot lua_state_slots[LUA_MSG_COMPONENT_CAP];
static DEFINE_SPINLOCK(lua_state_slots_lock);
static volatile int          lua_state_count = 0;
static volatile int          lua_session_runs;  /* slots with session_task set */

/* Heap tag of the state in `slot` (lua_heap_realloc); never 0. */
static uint32_t lua_state_slot_owner(const struct lua_state_slot *slot)
{
    return (uint32_t)(slot - lua_state_slots) + 1u;
}

static struct lua_state_slot *lua_state_slot_from_state(lua_State *L)
{
    if (!L) return NULL;
    return *(struct lua_state_slot **)lua_getextraspace(L);
}

static int lua_state_component_idx(lua_State *L)
{
    struct lua_state_slot *slot = lua_state_slot_from_state(L);
    return slot ? slot->component_idx : -1;
}

/* ============================================================================
 * Lua-task context (#208); see "Lua-defined task trampoline" below.
 * ============================================================================ */

#define LUA_TASK_NAME_LEN 32

struct lua_task_ctx {
    uint8_t active;                     /* claimed; __atomic access only */
    char name[LUA_TASK_NAME_LEN];
    uint8_t *bytecode;
    size_t bytecode_len;
    size_t bytecode_pages;
    /* The task's lua_State slot while it holds one. Written only under
     * lua_state_slots_lock, with the slot itself, so a kill at any point
     * leaves both or neither (#1555). */
    struct lua_state_slot *slot;
};

static struct lua_task_ctx lua_task_ctxs[LUA_TASK_MAX_CTX];

/* Reserve a slot and count the state, before anything of it is allocated:
 * lua_state_slot_release() resets the heap when the count reaches 0. */
static struct lua_state_slot *lua_state_slot_alloc(struct lua_task_ctx *ctx)
{
    struct lua_state_slot *slot = NULL;
    irq_flags_t flags = spin_lock_irqsave(&lua_state_slots_lock);
    for (int i = 0; i < LUA_MSG_COMPONENT_CAP; i++) {
        if (!lua_state_slots[i].active) {
            slot = &lua_state_slots[i];
            slot->active = 1;
            slot->L = NULL;
            slot->component_idx = LUA_MSG_COMPONENT_BASE + i;
            slot->warn_on = 0;
            slot->warn_cont = 0;
            slot->draining = 0;         /* set if killed in a callback */
            slot->closing = 0;
            slot->ctx = ctx;
            slot->owner = kill_defer_task_token();
            slot->session_task = NULL;
            slot->session_io = NULL;
            slot->closed_at = 0;
            if (ctx) ctx->slot = slot;
            lua_state_count++;
            break;
        }
    }
    spin_unlock_irqrestore(&lua_state_slots_lock, flags);
    return slot;
}

/* Give back a slot whose state's memory is already freed. With the last
 * state gone the shared Lua heap is reset, under the lock that a new state
 * needs to be counted before it allocates. */
static void lua_state_slot_release(struct lua_state_slot *slot)
{
    extern void heap_reset(void);

    irq_flags_t flags = spin_lock_irqsave(&lua_state_slots_lock);
    if (slot->ctx) slot->ctx->slot = NULL;
    slot->ctx = NULL;
    slot->active = 0;
    slot->L = NULL;
    slot->component_idx = 0;
    if (slot->session_task) {           /* not closed, but dropped */
        lua_session_runs--;
        slot->session_task = NULL;
        slot->session_io = NULL;
    }
    if (--lua_state_count == 0) {
        heap_reset();
    }
    spin_unlock_irqrestore(&lua_state_slots_lock, flags);
}

/* ============================================================================
 * Scripts whose remote client is gone (#1695)
 *
 * slm.try_getc() and slm.sleep() raise "session closed", but a script can
 * catch that, or call neither. So net_poll() also sets a Lua hook in every
 * state that a closed session runs. LUA_CLOSE_GRACE_MS after the close, the
 * hook raises at every VM instruction: a pcall catches one error, and the
 * next instruction after it raises again, until the script has unwound.
 * The hook is set only then because a hook makes all Lua code run about half
 * as fast.
 *
 * The hook comes in two steps, because lua_sethook() walks the call list,
 * which only the script's own task may do, or another while that is stopped:
 *  1. lua_session_mark(), at any time: Lua's hook for calls and returns.
 *     It needs no walk. It fires in the script's task when the script makes
 *     a call or a C function returns, and then sets the count hook there.
 *  2. lua_session_trap(), with the task stopped: the count hook. For a script
 *     that makes no calls.
 * Only the count hook raises, so the error always comes from Lua code of the
 * script and never replaces the call of a C function.
 * Lua keeps hooks per coroutine. Scripts have no coroutine library; with one,
 * the coroutine that runs would need the hook too.
 *
 * Finalizers: those that lua_close() runs get until LUA_CLOSE_LIMIT_MS after
 * the close. Then the running one is ended like a script, and those that have
 * not started are dropped. Lua runs finalizers with hooks off, but each in a
 * protected call, so __wrap_luaD_pcall() does both: it turns hooks on for it
 * and empties the list. A dropped object is on no list of Lua's any more; its
 * memory goes with lua_heap_free_owner() in lua_slm_close().
 *
 * Lifetime: net_poll() touches a state only while its slot has session_task
 * set, and under lua_state_slots_lock. The memory of a lua_State is freed in
 * one place, lua_slm_alloc(), which clears session_task under that lock
 * first (lua_session_state_freed). So the poll finds a live state or none.
 * Until then the state may be closing: the finalizers that lua_close() runs
 * can be ended too.
 * ============================================================================ */

#define LUA_CLOSE_GRACE_MS  1000u       /* for a script's own clean-up */
#define LUA_CLOSE_LIMIT_MS  2000u       /* for the finalizers at its end */

#if defined(ENABLE_BOOT_TESTS)
volatile uint32_t lua_slm_close_grace_ms_for_test = LUA_CLOSE_GRACE_MS;
volatile uint32_t lua_slm_close_limit_ms_for_test = LUA_CLOSE_LIMIT_MS;
void (*volatile lua_slm_pcall_hook_for_test)(void);
#define LUA_CLOSE_GRACE  lua_slm_close_grace_ms_for_test
#define LUA_CLOSE_LIMIT  lua_slm_close_limit_ms_for_test
#else
#define LUA_CLOSE_GRACE  LUA_CLOSE_GRACE_MS
#define LUA_CLOSE_LIMIT  LUA_CLOSE_LIMIT_MS
#endif

/* By the heap tag, which stays while lua_close() runs finalizers;
 * lua_state_slot_from_state() is NULL by then. */
static struct lua_state_slot *lua_state_slot_by_tag(lua_State *L)
{
    void *tag;
    (void)lua_getallocf(L, &tag);
    return &lua_state_slots[(uintptr_t)tag - 1u];
}

/* Whether the session is seen closed, `ms` ago or longer. */
static bool lua_session_closed_for(const struct lua_state_slot *slot, uint32_t ms)
{
    const uint64_t closed_at = __atomic_load_n(&slot->closed_at, __ATOMIC_RELAXED);
    return closed_at != 0 &&
           timer_get_count() - closed_at >= timer_get_frequency() / 1000u * ms;
}

static void lua_closed_hook(lua_State *L, lua_Debug *ar)
{
    const struct lua_state_slot *slot = lua_state_slot_by_tag(L);
    if (!lua_session_closed_for(slot, 0)) {
        return;     /* another CPU just set the hook, and this not visible yet */
    }
    if (ar->event != LUA_HOOKCOUNT) {
        lua_sethook(L, lua_closed_hook, LUA_MASKCOUNT, 1);
        return;
    }
    if (lua_session_closed_for(slot, slot->closing ? LUA_CLOSE_LIMIT
                                                   : LUA_CLOSE_GRACE)) {
        /* Past the message handler of an xpcall, which could go on for ever:
         * Lua would run it with hooks off. The xpcall restores errfunc. */
        L->errfunc = 0;
        luaL_error(L, "session closed");
    }
}

/* The linker sends the luaD_pcall() calls of Lua's other files here (--wrap):
 * pcall and xpcall, and GCTM() for each finalizer. After an error luaD_pcall()
 * puts allowhook back to what it was on entry, so it has to be on by then, or
 * a loop around a pcall in a finalizer would go on with hooks off. */
int __real_luaD_pcall(lua_State *L, Pfunc func, void *u, ptrdiff_t oldtop,
                      ptrdiff_t ef);
int __wrap_luaD_pcall(lua_State *L, Pfunc func, void *u, ptrdiff_t oldtop,
                      ptrdiff_t ef);

static void *lua_slm_alloc(void *ud, void *ptr, size_t osize, size_t nsize);

int __wrap_luaD_pcall(lua_State *L, Pfunc func, void *u, ptrdiff_t oldtop,
                      ptrdiff_t ef)
{
#if defined(ENABLE_BOOT_TESTS)
    void (*hook)(void) = lua_slm_pcall_hook_for_test;
    if (hook) hook();
#endif
    if (lua_session_runs != 0 && lua_getallocf(L, NULL) == lua_slm_alloc) {
        const struct lua_state_slot *slot = lua_state_slot_by_tag(L);
        if (lua_session_closed_for(slot, 0)) {
            L->allowhook = 1;
        }
        if (lua_session_closed_for(slot, LUA_CLOSE_LIMIT)) {
            G(L)->tobefnz = NULL;
        }
    }
    return __real_luaD_pcall(L, func, u, oldtop, ef);
}

/* `task` runs the state for the session of `io` (NULL: a session that is
 * over). task == NULL: no longer. */
static void lua_session_watch_locked(struct lua_state_slot *slot,
                                     const struct task *task,
                                     struct shell_io *io)
{
    lua_session_runs += (task != NULL) - (slot->session_task != NULL);
    slot->session_task = task;
    slot->session_io = io;
}

static void lua_session_watch(lua_State *L, const struct task *task,
                              struct shell_io *io)
{
    irq_flags_t flags = spin_lock_irqsave(&lua_state_slots_lock);
    lua_session_watch_locked(lua_state_slot_by_tag(L), task, io);
    spin_unlock_irqrestore(&lua_state_slots_lock, flags);
}

/* From lua_slm_alloc(), before it frees `ptr` of the state with this heap
 * tag: ends the watch if that is the lua_State itself. lua_getextraspace()
 * is where its block starts. Returns whether it is. */
static bool lua_session_state_freed(uintptr_t tag, const void *ptr)
{
    struct lua_state_slot *slot = &lua_state_slots[tag - 1u];
    if (!slot->L || ptr != lua_getextraspace(slot->L)) {
        return false;
    }
    irq_flags_t flags = spin_lock_irqsave(&lua_state_slots_lock);
    lua_session_watch_locked(slot, NULL, NULL);
    slot->L = NULL;
    spin_unlock_irqrestore(&lua_state_slots_lock, flags);
    return true;
}

#if defined(ENABLE_BOOT_TESTS)
/* Watched slots, or -1 if the count that net_poll() looks at is wrong. */
int lua_slm_session_watches_for_test(void)
{
    int n = 0;
    irq_flags_t flags = spin_lock_irqsave(&lua_state_slots_lock);
    for (int i = 0; i < LUA_MSG_COMPONENT_CAP; i++) {
        n += lua_state_slots[i].session_task != NULL;
    }
    n = n == lua_session_runs ? n : -1;
    spin_unlock_irqrestore(&lua_state_slots_lock, flags);
    return n;
}
#endif

void lua_slm_session_begin(lua_State *L)
{
    struct shell_session *s = shell_session_current();
    if (s && s->id != 0 && s->io && s->io->is_open) {
        lua_session_watch(L, task_current(), s->io);
    }
}

void lua_slm_session_end(lua_State *L)
{
    lua_session_watch(L, NULL, NULL);
}

void lua_slm_session_close(lua_State *L)
{
    lua_session_watch(L, task_current(), NULL);
    lua_slm_close(L);
}

/* Step 1. The task may be running, on any CPU: these are stores to fields
 * that Lua reads on their own (`hook` and `hookmask` are volatile for this). */
static void lua_session_mark(struct lua_state_slot *slot)
{
    lua_State *L = slot->L;
    if (slot->closed_at == 0) {
        __atomic_store_n(&slot->closed_at, timer_get_count() | 1u,
                         __ATOMIC_RELAXED);
        L->hook = lua_closed_hook;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        L->hookmask = LUA_MASKCALL | LUA_MASKRET;
    }
    /* Lua turns hooks off for each finalizer, which may not end. */
    L->allowhook = 1;
}

/* Step 2. */
static void lua_session_trap(void *arg)
{
    struct lua_state_slot *slot = arg;
    lua_sethook(slot->L, lua_closed_hook, LUA_MASKCOUNT, 1);
}

/*
 * Runs in net_poll()'s task on CPU 0, where every remote session's task is
 * pinned too. Step 2 needs the session's task in this CPU's run queue, and
 * locks the queue, so that the task can't run anywhere meanwhile. The script
 * is then stopped as by a signal, and lua_sethook() may be called from a
 * signal handler.
 *
 * Step 2 does not reach a task that sleeps, which ends by step 1 when its C
 * call returns, or one that somebody pinned to another CPU (slm.task_pin).
 * The latter goes on for as long as it makes no call at all.
 *
 * Repeated on each poll: the stopped script can be just about to clear the
 * trap flag that lua_sethook() sets, and each finalizer turns hooks off.
 */
void lua_slm_poll_closed_sessions(void)
{
    if (lua_session_runs == 0) return;
    irq_flags_t flags = spin_lock_irqsave(&lua_state_slots_lock);
    for (int i = 0; i < LUA_MSG_COMPONENT_CAP; i++) {
        struct lua_state_slot *slot = &lua_state_slots[i];
        struct shell_io *io = slot->session_io;
        if (!slot->session_task || (io && io->is_open(io))) continue;
        lua_session_mark(slot);
        (void)sched_call_while_stopped(slot->session_task, lua_session_trap, slot);
    }
    spin_unlock_irqrestore(&lua_state_slots_lock, flags);
}

/* Match a Lua subscription pattern against an actual delivered topic.
 * Exact match OR (for patterns ending in "/*") prefix match up to the '*'. */
static int lua_msg_topic_matches(const struct lua_msg_sub *sub, const char *topic)
{
    if (sub->wildcard) {
        for (uint8_t i = 0; i < sub->prefix_len; i++) {
            if (topic[i] == '\0' || topic[i] != sub->pattern[i]) return 0;
        }
        return 1;
    }
    /* Exact */
    for (uint8_t i = 0; i < LUA_MSG_TOPIC_LEN; i++) {
        if (sub->pattern[i] != topic[i]) return 0;
        if (sub->pattern[i] == '\0') return 1;
    }
    return 1;
}

/* lua_msg_drain()'s protected call: (callback, topic, data), the last two
 * as C strings in light userdata, because lua_pushstring() can raise. */
static int lua_msg_call(lua_State *L)
{
    lua_pushstring(L, (const char *)lua_touserdata(L, 2));
    lua_replace(L, 2);
    lua_pushstring(L, (const char *)lua_touserdata(L, 3));
    lua_replace(L, 3);
    lua_call(L, 2, 0);
    return 0;
}

/* Drain pending router messages for the Lua subscriber pool and invoke
 * matching callbacks on the given state. Safe to call at any yield point;
 * any error raised by a callback is swallowed (logged to UART) so one
 * bad subscriber cannot wedge the drain loop.
 *
 * Does nothing when called from a callback (#1697). The message is not
 * acknowledged until its callbacks have returned, so a nested drain would
 * get it again, and would free the mailbox that `data` points into.
 * Nothing here may raise a Lua error outside lua_pcall(): it would leave
 * `draining` set, and the state would get no more messages. */
static void lua_msg_drain(lua_State *L)
{
    struct lua_state_slot *slot = lua_state_slot_from_state(L);
    if (!slot || slot->draining) return;
    int component_idx = slot->component_idx;
    slot->draining = 1;

    /* The drain cap bounds work done per yield/sleep/read_line so a
     * flooded router mailbox cannot starve the main Lua thread. PR #217
     * review raised concerns about message loss under high throughput.
     * Messages are NOT lost — the router holds the next one until the
     * next drain — but we do introduce latency up to one drain cycle
     * per LUA_MSG_DRAIN_BATCH messages. 256 is tuned to be much larger
     * than realistic demo load while still cheap enough that we return
     * to the caller within a few milliseconds at worst. Scripts with
     * genuinely high subscriber fan-in should call slm.msg_drain() in
     * a tight loop themselves. */
#define LUA_MSG_DRAIN_BATCH 256
    for (int guard = 0; guard < LUA_MSG_DRAIN_BATCH; guard++) {
        int handles[LUA_MSG_MAX_SUBS];
        int handle_count = 0;
        char topic_buf[LUA_MSG_TOPIC_LEN];
        const char *data = msg_router_receive(component_idx, topic_buf);
        if (!data) break;

        irq_flags_t flags = spin_lock_irqsave(&lua_msg_subs_lock);
        for (int i = 0; i < LUA_MSG_MAX_SUBS; i++) {
            struct lua_msg_sub *s = &lua_msg_subs[i];
            if (!s->active || s->L != L) continue;
            if (!lua_msg_topic_matches(s, topic_buf)) continue;
            handles[handle_count++] = s->handle;
        }
        spin_unlock_irqrestore(&lua_msg_subs_lock, flags);

        for (int i = 0; i < handle_count; i++) {
            int ref = LUA_NOREF;

            flags = spin_lock_irqsave(&lua_msg_subs_lock);
            for (int j = 0; j < LUA_MSG_MAX_SUBS; j++) {
                struct lua_msg_sub *s = &lua_msg_subs[j];
                if (!s->active || s->L != L) continue;
                if (s->handle != handles[i]) continue;
                if (!lua_msg_topic_matches(s, topic_buf)) continue;
                ref = s->ref;
                break;
            }
            spin_unlock_irqrestore(&lua_msg_subs_lock, flags);

            if (ref == LUA_NOREF) {
                continue;
            }

            lua_pushcfunction(L, lua_msg_call);
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1)) {
                lua_pop(L, 2);
                continue;
            }
            lua_pushlightuserdata(L, topic_buf);
            lua_pushlightuserdata(L, (void *)(uintptr_t)data);
            if (lua_pcall(L, 3, 0, 0) != LUA_OK) {
                const char *err = lua_error_text(L);
                shell_printf("[lua msg_subscribe] callback error: %s\n",
                            err ? err : "(unknown)");
                lua_pop(L, 1);
            }
        }

        msg_router_ack(component_idx);
    }
    slot->draining = 0;
}

/**
 * slm.msg_subscribe(topic, fn) - Register a Lua callback for a topic.
 *
 * The callback is invoked as `fn(topic, data)` on the next drain point
 * (`slm.yield`, `slm.sleep`, `slm.read_line`) with pending matching
 * messages. Topics ending in "/*" match any topic with that prefix.
 *
 * Returns a subscription handle (integer >= 1) on success, nil if the
 * Lua subscription pool is full (LUA_MSG_MAX_SUBS), or in a finalizer that
 * runs while the state is closed.
 */
static int l_msg_subscribe(lua_State *L) {
    if (!L) return 0;
    const char *topic = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (lua_state_component_idx(L) < 0) {
        /* lua_slm_close() has given the state's subscriptions back already:
         * one made now would stay for ever (#1695). */
        lua_pushnil(L);
        return 1;
    }

    /* Copy pattern into fixed buffer, compute wildcard metadata */
    char buf[LUA_MSG_TOPIC_LEN];
    size_t tlen = 0;
    while (topic[tlen] && tlen < LUA_MSG_TOPIC_LEN - 1) {
        buf[tlen] = topic[tlen];
        tlen++;
    }
    buf[tlen] = '\0';

    int wildcard = 0;
    uint8_t prefix_len = (uint8_t)tlen;
    if (tlen >= 2 && buf[tlen - 1] == '*') {
        wildcard = 1;
        prefix_len = (uint8_t)(tlen - 1);  /* everything before the '*' */
    }

    /* Reference the callback before taking lua_msg_subs_lock (#1449).
     * luaL_ref can grow the registry, and an allocation failure raises a
     * Lua error (longjmp) out of this function: under the lock that left
     * it held with IRQs masked, and the next msg.subscribe or drain on
     * this CPU spun forever. Nothing between lock and unlock below may
     * raise a Lua error: only plain C and msg_router_subscribe run there.
     * (luaL_unref, which msg.unsubscribe and the state cleanup call under
     * the lock, writes existing registry slots and does not allocate.) */
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);

    irq_flags_t flags = spin_lock_irqsave(&lua_msg_subs_lock);
    /* Find a free slot */
    int slot = -1;
    for (int i = 0; i < LUA_MSG_MAX_SUBS; i++) {
        if (!lua_msg_subs[i].active) { slot = i; break; }
    }
    if (slot < 0) {
        spin_unlock_irqrestore(&lua_msg_subs_lock, flags);
        luaL_unref(L, LUA_REGISTRYINDEX, ref);
        lua_pushnil(L);
        return 1;
    }

    struct lua_msg_sub *s = &lua_msg_subs[slot];
    s->handle = lua_msg_next_handle++;
    s->ref = ref;
    s->L = L;
    s->component_idx = lua_state_component_idx(L);
    for (size_t i = 0; i < LUA_MSG_TOPIC_LEN; i++) s->pattern[i] = buf[i];
    s->wildcard = (uint8_t)wildcard;
    s->prefix_len = prefix_len;
    s->active = 1;

    /* msg_router_subscribe is NOT idempotent — each call consumes a
     * fresh subscriber slot on the topic and delivers a copy of every
     * message into its own mailbox. Dedup at the Lua layer so a single
     * topic only has one router subscription no matter how many Lua
     * callbacks want it. */
    int already_subscribed_at_router = 0;
    for (int i = 0; i < LUA_MSG_MAX_SUBS; i++) {
        if (i == slot || !lua_msg_subs[i].active) continue;
        if (lua_msg_subs[i].component_idx != s->component_idx) continue;
        int eq = 1;
        for (int k = 0; k < LUA_MSG_TOPIC_LEN; k++) {
            if (lua_msg_subs[i].pattern[k] != s->pattern[k]) { eq = 0; break; }
            if (s->pattern[k] == '\0') break;
        }
        if (eq) { already_subscribed_at_router = 1; break; }
    }
    if (!already_subscribed_at_router) {
        if (msg_router_subscribe((const uint8_t *)buf, s->component_idx) != 0) {
            s->active = 0;
            spin_unlock_irqrestore(&lua_msg_subs_lock, flags);
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
            lua_pushnil(L);
            return 1;
        }
    }
    spin_unlock_irqrestore(&lua_msg_subs_lock, flags);

    lua_pushinteger(L, (lua_Integer)s->handle);
    return 1;
}

/**
 * slm.msg_unsubscribe(handle) - Remove a Lua subscription.
 *
 * Returns true on success, false if this script has no subscription with
 * that handle: handles are small integers shared by all states, and another
 * state may be running on another CPU, so its registry must not be touched
 * (#1873). The router-side
 * subscription is left in place — msg_router does not expose per-topic
 * unsubscribe — but once no Lua sub matches, the drain loop stops
 * delivering the message to Lua (and ack discards it from the mailbox).
 */
static int l_msg_unsubscribe(lua_State *L) {
    if (!L) return 0;
    lua_Integer handle = luaL_checkinteger(L, 1);
    /* The owner is the state's slot, not `L`: a coroutine has its own
     * lua_State but shares the slot and the registry. */
    const int component_idx = lua_state_component_idx(L);
    irq_flags_t flags = spin_lock_irqsave(&lua_msg_subs_lock);
    for (int i = 0; i < LUA_MSG_MAX_SUBS; i++) {
        struct lua_msg_sub *s = &lua_msg_subs[i];
        if (s->active && s->handle == handle &&
            s->component_idx == component_idx) {
            luaL_unref(L, LUA_REGISTRYINDEX, s->ref);
            s->active = 0;
            spin_unlock_irqrestore(&lua_msg_subs_lock, flags);
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    spin_unlock_irqrestore(&lua_msg_subs_lock, flags);
    lua_pushboolean(L, 0);
    return 1;
}

/**
 * slm.msg_drain() - Manually poll pending messages and invoke callbacks.
 *
 * Normally scripts don't need to call this — drains happen automatically
 * at slm.yield / slm.sleep / slm.read_line. Exposed for scripts that
 * compute without yielding and want to tick the subscriber pipeline.
 */
static int l_msg_drain(lua_State *L) {
    if (!L) return 0;
    lua_msg_drain(L);
    return 0;
}

#if defined(ENABLE_BOOT_TESTS)
/* Kernel-test hooks (kernel/tests/test_s5_l6.c, #1449): whether
 * lua_msg_subs_lock is held, and a release for a test that finds it left
 * held (so the suite can go on and report the failure). Boot-test
 * builds only. */
bool lua_msg_subs_lock_held_for_test(void)
{
    return spin_is_locked(&lua_msg_subs_lock) != 0;
}

void lua_msg_subs_force_unlock_for_test(void)
{
    spin_unlock(&lua_msg_subs_lock);
}
#endif

/* Forget the subscriptions of a killed task's state (#1555), without
 * touching the state: its registry goes with its heap blocks. */
static void lua_msg_subs_drop(int component_idx)
{
    irq_flags_t flags = spin_lock_irqsave(&lua_msg_subs_lock);
    for (int i = 0; i < LUA_MSG_MAX_SUBS; i++) {
        if (lua_msg_subs[i].active &&
            lua_msg_subs[i].component_idx == component_idx) {
            lua_msg_subs[i].active = 0;
        }
    }
    spin_unlock_irqrestore(&lua_msg_subs_lock, flags);
}

/* Teardown helper — release all Lua refs belonging to this state and
 * ask the router to drop the Lua mailbox if no Lua sub remains. Called
 * from lua_slm_close. Matches by slot, so that a coroutine's subscriptions
 * go too: one left behind would belong to the next state in the slot. */
static void lua_msg_subs_cleanup(lua_State *L) {
    int component_idx = lua_state_component_idx(L);
    irq_flags_t flags = spin_lock_irqsave(&lua_msg_subs_lock);
    for (int i = 0; i < LUA_MSG_MAX_SUBS; i++) {
        struct lua_msg_sub *s = &lua_msg_subs[i];
        if (!s->active) continue;
        if (s->component_idx == component_idx) {
            luaL_unref(L, LUA_REGISTRYINDEX, s->ref);
            s->active = 0;
        }
    }
    spin_unlock_irqrestore(&lua_msg_subs_lock, flags);
    if (component_idx >= 0) {
        msg_router_unsubscribe_all(component_idx);
    }
}

/* ============================================================================
 * Scheduler Bindings
 * ============================================================================ */

/**
 * slm.sched_policy() - Get current scheduler policy name
 * Returns string
 */
static int l_sched_policy(lua_State *L) {
    if (!L) return 0;
    lua_pushstring(L, sched_get_policy());
    return 1;
}

/**
 * slm.sched_stats() - Get scheduler statistics
 * Returns table: {task_count, ready_count, context_switches, timer_ticks, policy}
 */
static int l_sched_stats(lua_State *L) {
    if (!L) return 0;
    struct sched_stats stats;
    scheduler_get_stats(&stats);

    lua_createtable(L, 0, 5);

    lua_pushinteger(L, (lua_Integer)stats.task_count);
    lua_setfield(L, -2, "task_count");

    lua_pushinteger(L, (lua_Integer)stats.ready_count);
    lua_setfield(L, -2, "ready_count");

    lua_pushinteger(L, (lua_Integer)stats.context_switches);
    lua_setfield(L, -2, "context_switches");

    lua_pushinteger(L, (lua_Integer)stats.timer_ticks);
    lua_setfield(L, -2, "timer_ticks");

    lua_pushstring(L, sched_get_policy());
    lua_setfield(L, -2, "policy");

    return 1;
}

#if defined(CONFIG_AI_SCHEDULER)
/* AI decision-trace Lua bindings (#880, sub-ticket of #61). C
 * implementations live in kernel/sched/ai/sched_trace_ai.c. */
#include "sched_trace_ai.h"

/**
 * slm.sched_aitrace_start() - Begin capturing AI scheduler decisions
 * Returns nothing
 */
static int l_sched_aitrace_start(lua_State *L) {
    (void)L;
    sched_trace_ai_start();
    return 0;
}

/**
 * slm.sched_aitrace_stop() - Stop capturing
 */
static int l_sched_aitrace_stop(lua_State *L) {
    (void)L;
    sched_trace_ai_stop();
    return 0;
}

/**
 * slm.sched_aitrace_clear() - Drop all recorded events
 */
static int l_sched_aitrace_clear(lua_State *L) {
    (void)L;
    sched_trace_ai_clear();
    return 0;
}

/**
 * slm.sched_aitrace_dump(path) - Write the trace to a VFS path
 * Returns bytes written on success, nil on failure.
 */
static int l_sched_aitrace_dump(lua_State *L) {
    if (!L) return 0;
    const char *path = luaL_checkstring(L, 1);
    size_t n = sched_trace_ai_dump_to_path(path);
    if (n == 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, (lua_Integer)n);
    }
    return 1;
}

/**
 * slm.sched_aitrace_stats() - Return capture stats
 * Returns table: {enabled, used, total, dropped, dump_size}
 */
static int l_sched_aitrace_stats(lua_State *L) {
    if (!L) return 0;
    lua_createtable(L, 0, 5);
    lua_pushboolean(L, sched_trace_ai_is_enabled());
    lua_setfield(L, -2, "enabled");
    lua_pushinteger(L, (lua_Integer)sched_trace_ai_records_used());
    lua_setfield(L, -2, "used");
    lua_pushinteger(L, (lua_Integer)sched_trace_ai_total_events());
    lua_setfield(L, -2, "total");
    lua_pushinteger(L, (lua_Integer)sched_trace_ai_dropped());
    lua_setfield(L, -2, "dropped");
    lua_pushinteger(L, (lua_Integer)sched_trace_ai_dump_size());
    lua_setfield(L, -2, "dump_size");
    return 1;
}
#endif /* CONFIG_AI_SCHEDULER */

/**
 * slm.sched_set_policy(name) - Switch scheduler policy by name
 * Returns true on success, false on failure (unknown policy name)
 */
static int l_sched_set_policy(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);
    const struct sched_policy_ops *p = sched_find_policy(name);
    if (!p) {
        lua_pushboolean(L, 0);
        return 1;
    }
    int rc = sched_set_policy(p);
    lua_pushboolean(L, rc == 0);
    return 1;
}

/**
 * slm.sched_policy_list() - List available scheduler policies
 * Returns array of tables: {{name, active}, ...}
 */
static int l_sched_policy_list(lua_State *L) {
    if (!L) return 0;
    int count = sched_policy_count();
    const char *current = sched_get_policy();

    lua_createtable(L, count, 0);

    int idx = 1;
    for (int i = 0; i < count; i++) {
        const struct sched_policy_ops *p = sched_policy_get(i);
        if (!p) continue;

        lua_createtable(L, 0, 2);
        lua_pushstring(L, p->name);
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, strcmp(p->name, current) == 0);
        lua_setfield(L, -2, "active");
        lua_rawseti(L, -2, idx++);
    }

    return 1;
}

/**
 * slm.ai_sched_stats() - Get AI scheduler statistics (if CONFIG_AI_SCHEDULER enabled)
 * Returns table: {decisions, fallbacks, avg_latency_ns, histogram={...}}
 * Returns nil if AI scheduler is not compiled in.
 */
static int l_ai_sched_stats(lua_State *L) {
    if (!L) return 0;
#if defined(CONFIG_AI_SCHEDULER)
    extern void sched_ai_get_stats(const char *, uint32_t *, uint32_t *,
                                   uint64_t *, const uint32_t **, int *);

    const char *policy = sched_get_policy();
    uint32_t decisions = 0, fallbacks = 0;
    uint64_t avg_lat = 0;
    const uint32_t *hist = NULL;
    int n_actions = 0;

    sched_ai_get_stats(policy, &decisions, &fallbacks, &avg_lat, &hist, &n_actions);

    lua_createtable(L, 0, 5);

    lua_pushstring(L, policy);
    lua_setfield(L, -2, "policy");

    lua_pushinteger(L, (lua_Integer)decisions);
    lua_setfield(L, -2, "decisions");

    lua_pushinteger(L, (lua_Integer)fallbacks);
    lua_setfield(L, -2, "fallbacks");

    lua_pushinteger(L, (lua_Integer)avg_lat);
    lua_setfield(L, -2, "avg_latency_ns");

    if (hist && n_actions > 0) {
        lua_createtable(L, n_actions, 0);
        for (int i = 0; i < n_actions; i++) {
            lua_pushinteger(L, (lua_Integer)hist[i]);
            lua_rawseti(L, -2, i + 1);
        }
        lua_setfield(L, -2, "histogram");
    }
#else
    lua_pushnil(L);
#endif
    return 1;
}

/**
 * slm.sched_decision_rate() - Smoothed scheduler decision rate + percentile latencies.
 *
 * Returns table:
 *   {
 *     decisions_per_s, fallback_rate,
 *     p50_latency_ns, p90_latency_ns, p99_latency_ns,
 *     min_latency_ns, max_latency_ns, avg_latency_ns,
 *     total_decisions, total_fallbacks, total_ns,
 *     policy
 *   }
 *
 * Returns nil if AI scheduler is not compiled in or the active policy is
 * the heuristic (which doesn't populate the M1 stats — heuristic decisions
 * still happen but are not counted in the per-policy histogram).
 */
static int l_sched_decision_rate(lua_State *L) {
    if (!L) return 0;
#if defined(CONFIG_AI_SCHEDULER)
    extern int sched_ai_get_rate_stats(const char *,
                                       struct latency_hist *,
                                       uint64_t *, uint64_t *,
                                       uint64_t *, uint64_t *, uint64_t *);

    const char *policy = sched_get_policy();
    struct latency_hist hist;
    uint64_t decision_rate_q16 = 0, fallback_rate_q16 = 0;
    uint64_t total_decisions = 0, total_fallbacks = 0, total_ns = 0;

    if (sched_ai_get_rate_stats(policy, &hist,
                                &decision_rate_q16, &fallback_rate_q16,
                                &total_decisions, &total_fallbacks,
                                &total_ns) != 0) {
        lua_pushnil(L);
        return 1;
    }

    lua_createtable(L, 0, 12);

    lua_pushstring(L, policy);
    lua_setfield(L, -2, "policy");

    /* Q16.16 → integer events/s. Sub-1/s rates report 0; that's the
     * trade-off we accepted in §8.2 of the spec for an integer-only
     * rate counter that doesn't pull libm into hot scheduler paths. */
    lua_pushinteger(L, (lua_Integer)(decision_rate_q16 >> RATE_EWMA_Q16_SHIFT));
    lua_setfield(L, -2, "decisions_per_s");

    lua_pushinteger(L, (lua_Integer)(fallback_rate_q16 >> RATE_EWMA_Q16_SHIFT));
    lua_setfield(L, -2, "fallback_rate");

    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(&hist, 50));
    lua_setfield(L, -2, "p50_latency_ns");
    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(&hist, 90));
    lua_setfield(L, -2, "p90_latency_ns");
    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(&hist, 99));
    lua_setfield(L, -2, "p99_latency_ns");

    lua_pushinteger(L, (lua_Integer)hist.min_ns);
    lua_setfield(L, -2, "min_latency_ns");
    lua_pushinteger(L, (lua_Integer)hist.max_ns);
    lua_setfield(L, -2, "max_latency_ns");
    lua_pushinteger(L, (lua_Integer)(hist.count > 0 ? hist.sum_ns / hist.count : 0));
    lua_setfield(L, -2, "avg_latency_ns");

    lua_pushinteger(L, (lua_Integer)total_decisions);
    lua_setfield(L, -2, "total_decisions");
    lua_pushinteger(L, (lua_Integer)total_fallbacks);
    lua_setfield(L, -2, "total_fallbacks");
    lua_pushinteger(L, (lua_Integer)total_ns);
    lua_setfield(L, -2, "total_ns");
#else
    lua_pushnil(L);
#endif
    return 1;
}

/* Push a histogram snapshot as a Lua table with the standard shape used
 * by every `slm.latency_histogram(consumer)` branch. Keeps bucket-key
 * formatting in one place so future consumers (M4 telemetry, etc.)
 * don't multiply the duplication. */
static void push_latency_hist_table(lua_State *L,
                                    const struct latency_hist *hist,
                                    const char *consumer)
{
    lua_createtable(L, 0, 7);
    lua_pushstring(L, consumer);
    lua_setfield(L, -2, "consumer");

    /* Bucket sub-table keyed by lower-bound ns (as a string for
     * Lua-friendly numeric keys outside lua_Integer range — bucket
     * 31's lower bound is ~6.9e10, which fits in lua_Integer on
     * 64-bit but we use strings for stable JSON-like rendering). */
    lua_createtable(L, 0, LATENCY_HIST_BUCKETS);
    for (uint32_t i = 0; i < LATENCY_HIST_BUCKETS; i++) {
        if (hist->buckets[i] == 0) continue;
        char key[32];
        uint64_t low = latency_hist_bucket_low_ns(i);
        /* Hand-format: avoid pulling snprintf into this path. */
        int kpos = 0;
        char tmp[24];
        int t = 0;
        uint64_t v = low;
        if (v == 0) tmp[t++] = '0';
        while (v > 0) { tmp[t++] = '0' + (v % 10); v /= 10; }
        while (t > 0) key[kpos++] = tmp[--t];
        key[kpos] = '\0';
        lua_pushinteger(L, (lua_Integer)hist->buckets[i]);
        lua_setfield(L, -2, key);
    }
    lua_setfield(L, -2, "buckets");

    lua_pushinteger(L, (lua_Integer)hist->count);
    lua_setfield(L, -2, "total");
    lua_pushinteger(L, (lua_Integer)hist->min_ns);
    lua_setfield(L, -2, "min_ns");
    lua_pushinteger(L, (lua_Integer)hist->max_ns);
    lua_setfield(L, -2, "max_ns");
    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(hist, 50));
    lua_setfield(L, -2, "p50_ns");
    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(hist, 90));
    lua_setfield(L, -2, "p90_ns");
    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(hist, 99));
    lua_setfield(L, -2, "p99_ns");
}

/**
 * slm.latency_histogram(consumer) - Bucketed latency histogram.
 *
 * Consumer is one of: "sched", "eviction", "inference". Returns table:
 *   {
 *     buckets = { [low_ns_str] = count, ... },  -- only non-empty buckets
 *     total, min_ns, max_ns,
 *     p50_ns, p90_ns, p99_ns,
 *     consumer = <string>
 *   }
 *
 * Returns nil if the consumer name is unknown or the underlying
 * accessor fails (e.g., "sched" on a build without CONFIG_AI_SCHEDULER).
 */
static int l_latency_histogram(lua_State *L) {
    if (!L) return 0;
    const char *consumer = luaL_checkstring(L, 1);
    struct latency_hist hist;

#if defined(CONFIG_AI_SCHEDULER)
    if (strcmp(consumer, "sched") == 0) {
        extern int sched_ai_get_rate_stats(const char *,
                                           struct latency_hist *,
                                           uint64_t *, uint64_t *,
                                           uint64_t *, uint64_t *, uint64_t *);
        const char *policy = sched_get_policy();
        if (sched_ai_get_rate_stats(policy, &hist, NULL, NULL,
                                    NULL, NULL, NULL) != 0) {
            lua_pushnil(L);
            return 1;
        }
        push_latency_hist_table(L, &hist, "sched");
        return 1;
    }
#endif

    if (strcmp(consumer, "eviction") == 0) {
        if (admin_telemetry_get_eviction_stats(&hist, NULL, NULL,
                                               NULL, NULL, NULL) != 0) {
            lua_pushnil(L);
            return 1;
        }
        push_latency_hist_table(L, &hist, "eviction");
        return 1;
    }

    if (strcmp(consumer, "inference") == 0) {
        if (admin_telemetry_get_inference_stats(&hist, NULL, NULL,
                                                NULL, NULL, NULL) != 0) {
            lua_pushnil(L);
            return 1;
        }
        push_latency_hist_table(L, &hist, "inference");
        return 1;
    }

    lua_pushnil(L);
    return 1;
}

/**
 * slm.eviction_decision_rate() - Smoothed eviction rate + percentile latencies.
 *
 * Same shape as `slm.sched_decision_rate()` but for the eviction
 * `select_victim` site (Rust runtime). Returns table:
 *   { decisions_per_s, fallback_rate, p50_latency_ns, p90_latency_ns,
 *     p99_latency_ns, min_latency_ns, max_latency_ns, avg_latency_ns,
 *     total_decisions, total_fallbacks, total_ns }
 */
static int l_eviction_decision_rate(lua_State *L) {
    if (!L) return 0;
    struct latency_hist hist;
    uint64_t decision_rate_q16 = 0, fallback_rate_q16 = 0;
    uint64_t total_decisions = 0, total_fallbacks = 0, total_ns = 0;

    admin_telemetry_get_eviction_stats(&hist,
                                       &decision_rate_q16, &fallback_rate_q16,
                                       &total_decisions, &total_fallbacks,
                                       &total_ns);

    lua_createtable(L, 0, 11);

    lua_pushinteger(L, (lua_Integer)(decision_rate_q16 >> RATE_EWMA_Q16_SHIFT));
    lua_setfield(L, -2, "decisions_per_s");
    lua_pushinteger(L, (lua_Integer)(fallback_rate_q16 >> RATE_EWMA_Q16_SHIFT));
    lua_setfield(L, -2, "fallback_rate");

    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(&hist, 50));
    lua_setfield(L, -2, "p50_latency_ns");
    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(&hist, 90));
    lua_setfield(L, -2, "p90_latency_ns");
    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(&hist, 99));
    lua_setfield(L, -2, "p99_latency_ns");

    lua_pushinteger(L, (lua_Integer)hist.min_ns);
    lua_setfield(L, -2, "min_latency_ns");
    lua_pushinteger(L, (lua_Integer)hist.max_ns);
    lua_setfield(L, -2, "max_latency_ns");
    lua_pushinteger(L, (lua_Integer)(hist.count > 0 ? hist.sum_ns / hist.count : 0));
    lua_setfield(L, -2, "avg_latency_ns");

    lua_pushinteger(L, (lua_Integer)total_decisions);
    lua_setfield(L, -2, "total_decisions");
    lua_pushinteger(L, (lua_Integer)total_fallbacks);
    lua_setfield(L, -2, "total_fallbacks");
    lua_pushinteger(L, (lua_Integer)total_ns);
    lua_setfield(L, -2, "total_ns");

    return 1;
}

/**
 * slm.inference_rate() - Smoothed inference call rate + percentile latencies.
 *
 * M3 reports a single global series across all `slm.model_infer*`
 * call sites. Per-model breakdown (spec §6.2) is deferred to M4 with
 * the telemetry feed (per-topic counters give natural per-model
 * aggregation without a kernel-side fixed-size map).
 *
 * Returns table:
 *   { calls_per_s, errors_per_s, p50_ns, p99_ns, p50_latency_ns,
 *     p90_latency_ns, p99_latency_ns, min_latency_ns, max_latency_ns,
 *     avg_latency_ns, total_calls, total_errors, total_ns }
 */
static int l_inference_rate(lua_State *L) {
    if (!L) return 0;
    struct latency_hist hist;
    uint64_t calls_q16 = 0, errors_q16 = 0;
    uint64_t total_calls = 0, total_errors = 0, total_ns = 0;

    admin_telemetry_get_inference_stats(&hist,
                                        &calls_q16, &errors_q16,
                                        &total_calls, &total_errors,
                                        &total_ns);

    lua_createtable(L, 0, 11);

    lua_pushinteger(L, (lua_Integer)(calls_q16 >> RATE_EWMA_Q16_SHIFT));
    lua_setfield(L, -2, "calls_per_s");
    lua_pushinteger(L, (lua_Integer)(errors_q16 >> RATE_EWMA_Q16_SHIFT));
    lua_setfield(L, -2, "errors_per_s");

    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(&hist, 50));
    lua_setfield(L, -2, "p50_latency_ns");
    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(&hist, 90));
    lua_setfield(L, -2, "p90_latency_ns");
    lua_pushinteger(L, (lua_Integer)latency_hist_percentile(&hist, 99));
    lua_setfield(L, -2, "p99_latency_ns");

    lua_pushinteger(L, (lua_Integer)hist.min_ns);
    lua_setfield(L, -2, "min_latency_ns");
    lua_pushinteger(L, (lua_Integer)hist.max_ns);
    lua_setfield(L, -2, "max_latency_ns");
    lua_pushinteger(L, (lua_Integer)(hist.count > 0 ? hist.sum_ns / hist.count : 0));
    lua_setfield(L, -2, "avg_latency_ns");

    lua_pushinteger(L, (lua_Integer)total_calls);
    lua_setfield(L, -2, "total_calls");
    lua_pushinteger(L, (lua_Integer)total_errors);
    lua_setfield(L, -2, "total_errors");
    lua_pushinteger(L, (lua_Integer)total_ns);
    lua_setfield(L, -2, "total_ns");

    return 1;
}

/**
 * slm.telemetry_stats() - Telemetry feed introspection (M4).
 *
 * Returns a table with cumulative event counts per emitter topic plus
 * the topic name strings the operator can subscribe to via
 * `slm.telemetry_subscribe(topic, fn)`. Sample shape:
 *   {
 *     eviction = { topic = "tel.evi", published = 42 },
 *     inference = { topic = "tel.inf", published = 1234 },
 *     total_published = 1276,
 *   }
 */
static int l_telemetry_stats(lua_State *L) {
    if (!L) return 0;
    struct admin_telemetry_feed_stats st;
    admin_telemetry_get_feed_stats(&st);

    lua_createtable(L, 0, 3);

    lua_createtable(L, 0, 2);
    lua_pushstring(L, st.eviction_topic);
    lua_setfield(L, -2, "topic");
    lua_pushinteger(L, (lua_Integer)st.eviction_published);
    lua_setfield(L, -2, "published");
    lua_setfield(L, -2, "eviction");

    lua_createtable(L, 0, 2);
    lua_pushstring(L, st.inference_topic);
    lua_setfield(L, -2, "topic");
    lua_pushinteger(L, (lua_Integer)st.inference_published);
    lua_setfield(L, -2, "published");
    lua_setfield(L, -2, "inference");

    lua_pushinteger(L, (lua_Integer)(st.eviction_published +
                                     st.inference_published));
    lua_setfield(L, -2, "total_published");
    return 1;
}

/* ============================================================================
 * Model engine registry (admin & telemetry suite, M5)
 * ============================================================================ */

/**
 * slm.model_engines() - List the registered engines + per-kind status.
 *
 * Returns an array-style table:
 *   { { name=..., kind=..., state="READY"|"NOSYS"|"DISABLED", summary=... }, ... }
 */
static int l_model_engines(lua_State *L) {
    if (!L) return 0;
    const struct model_engine_info *engines[MODEL_KIND_COUNT];
    size_t n = model_engine_info_list(engines);

    lua_createtable(L, (int)n, 0);
    for (size_t i = 0; i < n; i++) {
        lua_createtable(L, 0, 4);
        lua_pushstring(L, engines[i]->name);
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, (lua_Integer)engines[i]->kind);
        lua_setfield(L, -2, "kind");
        const char *state =
            engines[i]->state == MODEL_ENGINE_READY    ? "READY"
          : engines[i]->state == MODEL_ENGINE_NOSYS    ? "NOSYS"
          : engines[i]->state == MODEL_ENGINE_DISABLED ? "DISABLED"
          :                                              "UNKNOWN";
        lua_pushstring(L, state);
        lua_setfield(L, -2, "state");
        lua_pushstring(L, engines[i]->summary);
        lua_setfield(L, -2, "summary");
        lua_rawseti(L, -2, (int)(i + 1));
    }
    return 1;
}

/**
 * slm.model_meta(name) - Read /mnt/files/models/<name>.meta and return the
 * parsed sidecar.
 *
 * Returns table on success: { name, kind, size, sha256, uploaded_ts_ms }.
 * Returns nil + error code on failure.
 */
static int l_model_meta(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);

    struct model_meta meta;
    int rc = model_meta_read(name, &meta);
    if (rc != MODEL_LAUNCH_OK) {
        lua_pushnil(L);
        lua_pushinteger(L, rc);
        return 2;
    }

    lua_createtable(L, 0, 5);
    lua_pushstring(L, meta.name[0] ? meta.name : name);
    lua_setfield(L, -2, "name");
    const char *kn = model_kind_name(meta.kind);
    lua_pushstring(L, kn ? kn : "");
    lua_setfield(L, -2, "kind");
    lua_pushinteger(L, (lua_Integer)meta.size);
    lua_setfield(L, -2, "size");
    lua_pushstring(L, meta.sha256);
    lua_setfield(L, -2, "sha256");
    lua_pushinteger(L, (lua_Integer)meta.uploaded_ts_ms);
    lua_setfield(L, -2, "uploaded_ts_ms");
    return 1;
}

/**
 * slm.model_launch(name) - Launch the model registered at /mnt/files/models/<name>.
 *
 * On success returns task_id (integer) + nil error. On failure returns
 * nil + a negative MODEL_LAUNCH_ERR_* code so callers can distinguish
 * NOMETA / BADMETA / NOSYS.
 */
static int l_model_launch(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);
    int task_id = -1;
    int rc = model_engine_launch(name, &task_id);
    if (rc != MODEL_LAUNCH_OK) {
        lua_pushnil(L);
        lua_pushinteger(L, rc);
        return 2;
    }
    lua_pushinteger(L, task_id);
    return 1;
}

/* ============================================================================
 * GPU consumer toggles (admin & telemetry suite, M2)
 * ============================================================================ */

/**
 * slm.gpu_use_set(consumer, enabled) - Enable or disable GPU dispatch for a consumer.
 *
 * @consumer: "sched" | "eviction" | "inference"
 * @enabled:  bool
 *
 * Returns (true) on success, or (false, "reason") on rejection. Disable
 * (enabled=false) always succeeds.
 */
static int l_gpu_use_set(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    bool enabled = lua_toboolean(L, 2);

    enum gpu_consumer c = gpu_consumer_from_name(name);
    if (c == GPU_CONSUMER_COUNT) {
        lua_pushboolean(L, 0);
        lua_pushfstring(L, "unknown consumer '%s'", name);
        return 2;
    }

    const char *reason = NULL;
    int rc = gpu_consumer_set(c, enabled, &reason);
    if (rc != 0) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, reason ? reason : "rejected");
        return 2;
    }

    lua_pushboolean(L, 1);
    return 1;
}

/**
 * slm.gpu_use_get(consumer) - Read the current toggle state.
 *
 * Returns bool (or nil if `consumer` is unknown).
 */
static int l_gpu_use_get(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    enum gpu_consumer c = gpu_consumer_from_name(name);
    if (c == GPU_CONSUMER_COUNT) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushboolean(L, gpu_consumer_enabled(c));
    return 1;
}

/**
 * slm.gpu_use_status() - Tabular status of all three consumers.
 *
 * Returns table:
 *   { sched=bool, eviction=bool, inference=bool, gpu_ready=bool,
 *     last_change_ms = { sched=N, eviction=N, inference=N } }
 */
static int l_gpu_use_status(lua_State *L) {
    if (!L) return 0;
    struct gpu_consumer_status st;
    gpu_consumer_status_get(&st);

    lua_createtable(L, 0, 5);

    lua_pushboolean(L, st.sched);
    lua_setfield(L, -2, "sched");
    lua_pushboolean(L, st.eviction);
    lua_setfield(L, -2, "eviction");
    lua_pushboolean(L, st.inference);
    lua_setfield(L, -2, "inference");
    lua_pushboolean(L, st.gpu_ready);
    lua_setfield(L, -2, "gpu_ready");

    lua_createtable(L, 0, 3);
    lua_pushinteger(L, (lua_Integer)st.sched_change_ms);
    lua_setfield(L, -2, "sched");
    lua_pushinteger(L, (lua_Integer)st.eviction_change_ms);
    lua_setfield(L, -2, "eviction");
    lua_pushinteger(L, (lua_Integer)st.inference_change_ms);
    lua_setfield(L, -2, "inference");
    lua_setfield(L, -2, "last_change_ms");

    return 1;
}

/* ============================================================================
 * Lua-defined task trampoline (#208)
 * ============================================================================
 *
 * slm.task_create(name, fn) dumps `fn` to Lua bytecode, stashes the blob in
 * a PMM-backed buffer, and spawns a kernel task whose entry point creates
 * a fresh lua_State, loads the bytecode, calls the function, and exits.
 * Isolates per-task state (no shared upvalues) at the cost of an extra
 * lua_State per task — the shared Lua heap tracks live-state count so
 * heap_reset only fires when every state is closed.
 *
 * Context pool is static (struct lua_task_ctx above); no malloc in the
 * binding hot path. The context and everything it names are released by
 * lua_task_release(), exactly once: by the task itself when the function
 * returns, or by the task's cleanup callback when it is killed (#1555).
 */

/* Accumulator for lua_dump — writes bytecode into a PMM-backed buffer as
 * lua_dump streams chunks. Tracks a current offset and a capacity; grows
 * the buffer by re-allocating a bigger region when needed. */
struct lua_dump_buf {
    uint8_t *data;
    size_t len;
    size_t cap;
    size_t pages;
    int oom;
};

static int lua_dump_writer(lua_State *L, const void *p, size_t sz, void *ud)
{
    (void)L;
    struct lua_dump_buf *b = (struct lua_dump_buf *)ud;
    if (b->oom) return 1;

    size_t need = b->len + sz;
    if (need > b->cap) {
        /* Double the buffer (or round up to multiple of page size). */
        size_t new_pages = b->pages * 2;
        if (new_pages < (need + 4095) / 4096) new_pages = (need + 4095) / 4096;
        if (new_pages < 1) new_pages = 1;
        uint8_t *nb = (uint8_t *)pmm_alloc_pages(new_pages);
        if (!nb) { b->oom = 1; return 1; }
        for (size_t i = 0; i < b->len; i++) nb[i] = b->data[i];
        if (b->data) pmm_free_pages(b->data, b->pages);
        b->data = nb;
        b->cap = new_pages * 4096;
        b->pages = new_pages;
    }
    const uint8_t *src = (const uint8_t *)p;
    for (size_t i = 0; i < sz; i++) b->data[b->len + i] = src[i];
    b->len += sz;
    return 0;
}

#if defined(ENABLE_BOOT_TESTS)
static uint32_t lua_task_idle_releases;     /* __atomic access only */

/* Kernel-test hook (kernel/tests/test_lua_task_kill.c, #1555): the
 * Lua-task resources in use right now. Boot-test builds only. */
void lua_slm_usage_for_test(struct lua_slm_usage *u)
{
    extern void msg_router_get_subscriptions(int component_idx,
                                             char (*topic_names)[16],
                                             int *count_out, int max_topics);

    u->task_ctxs = 0;
    for (int i = 0; i < LUA_TASK_MAX_CTX; i++) {
        if (__atomic_load_n(&lua_task_ctxs[i].active, __ATOMIC_ACQUIRE)) {
            u->task_ctxs++;
        }
    }

    u->state_slots = 0;
    irq_flags_t flags = spin_lock_irqsave(&lua_state_slots_lock);
    for (int i = 0; i < LUA_MSG_COMPONENT_CAP; i++) {
        if (lua_state_slots[i].active) {
            u->state_slots++;
        }
    }
    u->states = (uint32_t)lua_state_count;
    spin_unlock_irqrestore(&lua_state_slots_lock, flags);

    u->msg_subs = 0;
    flags = spin_lock_irqsave(&lua_msg_subs_lock);
    for (int i = 0; i < LUA_MSG_MAX_SUBS; i++) {
        if (lua_msg_subs[i].active) {
            u->msg_subs++;
        }
    }
    spin_unlock_irqrestore(&lua_msg_subs_lock, flags);

    u->router_subs = 0;
    for (int i = LUA_MSG_COMPONENT_BASE; i < LUA_MSG_COMPONENT_MAX; i++) {
        char name[1][16];       /* not written: room for 0 names */
        int n = 0;
        msg_router_get_subscriptions(i, name, &n, 0);
        u->router_subs += (uint32_t)n;
    }

    u->heap_bytes = (uint32_t)lua_heap_used_for_test();
    u->idle_releases = __atomic_load_n(&lua_task_idle_releases, __ATOMIC_RELAXED);
}
#endif

/*
 * Release what a Lua task holds and free its context. Also the task cleanup
 * callback (task_set_cleanup), run by task_destroy() once the killed task is
 * off its CPU: in the killer's task, or in the run-queue zombie reaper, on
 * the stack of whichever task called schedule(). So it must not block, print
 * or run Lua: a killed task's __gc finalizers never run, and its state is
 * not closed but dropped, because the kill can have stopped Lua at any
 * instruction. Every lock taken here is an irqsave lock, which a task
 * cannot have been killed (switched out) inside.
 */
static void lua_task_release(void *arg)
{
    struct lua_task_ctx *ctx = (struct lua_task_ctx *)arg;
    struct lua_state_slot *slot = ctx->slot;
#if defined(ENABLE_BOOT_TESTS)
    if (!__atomic_load_n(&ctx->active, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&lua_task_idle_releases, 1u, __ATOMIC_RELAXED);
    }
#endif
    if (slot) {
        lua_msg_subs_drop(slot->component_idx);
        msg_router_unsubscribe_all(slot->component_idx);
        (void)lua_heap_free_owner(lua_state_slot_owner(slot));
        lua_state_slot_release(slot);           /* clears ctx->slot */
    }
    if (ctx->bytecode) {
        pmm_free_pages(ctx->bytecode, ctx->bytecode_pages);
        ctx->bytecode = NULL;
    }
    __atomic_store_n(&ctx->active, 0, __ATOMIC_RELEASE);
}

/* As lua_task_release(), for the states of a shell session's task. */
void lua_slm_drop_task_states(uint64_t token)
{
    if (token == 0 || token == KILL_DEFER_NO_TASK) {
        return;
    }
    for (int i = 0; i < LUA_MSG_COMPONENT_CAP; i++) {
        struct lua_state_slot *slot = &lua_state_slots[i];
        irq_flags_t flags = spin_lock_irqsave(&lua_state_slots_lock);
        const bool mine = slot->active && !slot->ctx && slot->owner == token;
        if (mine) {
            /* First: lua_slm_poll_closed_sessions() may run beside this. */
            lua_session_watch_locked(slot, NULL, NULL);
            slot->L = NULL;
        }
        spin_unlock_irqrestore(&lua_state_slots_lock, flags);
        if (mine) {
            lua_msg_subs_drop(slot->component_idx);
            msg_router_unsubscribe_all(slot->component_idx);
            (void)lua_heap_free_owner(lua_state_slot_owner(slot));
            lua_state_slot_release(slot);
        }
    }
}

static void lua_task_entry(void *arg)
{
    struct lua_task_ctx *ctx = (struct lua_task_ctx *)arg;
    lua_State *L = lua_slm_newstate_mode(false, ctx);
    if (!L) {
        shell_printf("[lua task %s] failed to create state\n", ctx->name);
    } else {
        if (luaL_loadbuffer(L, (const char *)ctx->bytecode, ctx->bytecode_len,
                            ctx->name) != LUA_OK ||
            lua_pcall(L, 0, 0, 0) != LUA_OK) {
            const char *err = lua_error_text(L);
            shell_printf("[lua task %s] error: %s\n",
                        ctx->name, err ? err : "(unknown)");
        }
        lua_slm_close(L);
    }

    /* Disarm the cleanup and release in one step for a kill: a killed task
     * runs on until its next schedule(), which cannot come while IRQs are
     * masked, and task_destroy() reads the callback only after that. */
    irq_flags_t flags = irq_save();
    task_set_cleanup(task_current(), NULL, NULL);
    lua_task_release(ctx);
    irq_restore(flags);
    task_exit();
}

/**
 * slm.task_create(name, fn) - Spawn a new kernel task running a Lua function.
 *
 * `fn` is serialized to Lua bytecode via `lua_dump` and executed in a fresh
 * lua_State on the new task's stack. Returns the task id (>=1) on success
 * or nil on failure (full pool, allocation failure, bad arguments).
 *
 * The new state has no access to upvalues or globals from the caller —
 * it starts empty with the same `slm` module and standard libs as the
 * shell REPL. Scripts that need to pass data in must use the msg_router,
 * shared files, or arguments encoded into `fn`'s captured upvalues before
 * the `lua_dump` (which dumps bytecode only — upvalues are NOT captured).
 */
static int l_task_create(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);

    /* Grab a ctx slot before doing any allocation. */
    struct lua_task_ctx *ctx = NULL;
    for (int i = 0; i < LUA_TASK_MAX_CTX; i++) {
        /* Atomic claim: admin states in two tasks can be here at once. */
        uint8_t idle = 0;
        if (__atomic_compare_exchange_n(&lua_task_ctxs[i].active, &idle, 1,
                                        false, __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED)) {
            ctx = &lua_task_ctxs[i];
            break;
        }
    }
    if (!ctx) {
        lua_pushnil(L);
        return 1;
    }

    /* Copy name. */
    size_t nlen = 0;
    while (name[nlen] && nlen < LUA_TASK_NAME_LEN - 1) {
        ctx->name[nlen] = name[nlen];
        nlen++;
    }
    ctx->name[nlen] = '\0';

    /* Serialize the function via lua_dump. Start with 1 page (4 KB) which
     * handles any realistic short function; writer will grow as needed. */
    struct lua_dump_buf b = {0};
    b.pages = 1;
    b.cap = 4096;
    b.data = (uint8_t *)pmm_alloc_pages(1);
    if (!b.data) {
        lua_task_release(ctx);
        lua_pushnil(L);
        return 1;
    }

    lua_pushvalue(L, 2);
    int rc = lua_dump(L, lua_dump_writer, &b, /*strip=*/1);
    lua_pop(L, 1);  /* pop the function copy */

    if (rc != 0 || b.oom) {
        if (b.data) pmm_free_pages(b.data, b.pages);
        lua_task_release(ctx);
        lua_pushnil(L);
        return 1;
    }

    ctx->bytecode = b.data;
    ctx->bytecode_len = b.len;
    ctx->bytecode_pages = b.pages;

    struct task *t = task_create_with_priority(ctx->name, lua_task_entry,
                                               ctx, TASK_PRIORITY_NORMAL);
    if (!t) {
        lua_task_release(ctx);
        lua_pushnil(L);
        return 1;
    }
    task_set_cleanup(t, lua_task_release, ctx);

    /* The id before the add: once added, the task may run, exit and be
     * reaped on another CPU before this line continues (#1396). */
    uint32_t id = t->id;
    scheduler_add_task(t);

    lua_pushinteger(L, (lua_Integer)id);
    return 1;
}

/**
 * slm.task_kill(task_id) - Terminate a task.
 *
 * Goes through task_kill() (#1147), the same path as the shell's `kill`:
 * a task blocked in a wait (pi_mutex, sleep, message queue) is taken out of
 * that wait before its slot is reclaimed, a READY task is dequeued, a
 * running one stops at its next schedule(), and a task holding a pi_mutex
 * is refused. (It used to call scheduler_remove_task + task_destroy, which
 * did nothing to a blocked task yet returned true, and left a READY task
 * dequeued but unreclaimed.) Refuses the calling task (task_exit is the
 * path for self-termination) and the idle task id 0. A task inside an SLM
 * prompt is asked to stop and ends when the prompt has released what it held
 * (task_kill_deferring, #1636), or is stopped by force after
 * KILL_DEFER_WAIT_MS (#1641). Returns true when the task was killed and
 * its slot reclaimed, by force too, false on any refusal (unknown id, idle,
 * self, already terminated, holds a lock, did not settle) and while a kill
 * that could not be forced is still pending.
 */
static int l_task_kill(lua_State *L) {
    if (!L) return 0;
    lua_Integer task_id = luaL_checkinteger(L, 1);
    if (task_id <= 0) {           /* 0 is idle, negative is invalid */
        lua_pushboolean(L, 0);
        return 1;
    }

    struct task *t = task_get((uint32_t)task_id);
    if (!t || t->state == TASK_TERMINATED) {
        lua_pushboolean(L, 0);
        return 1;
    }
    /* The generation read at lookup: task_kill refuses (GONE) if the slot
     * is reused by the time it locks the task. */
    uint32_t gen = t->generation;

    /* Don't kill the task that's asking — task_exit is the right path for
     * self-termination and it doesn't return. task_kill refuses it too. */
    if (t == task_current()) {
        lua_pushboolean(L, 0);
        return 1;
    }

    /* As the shell's `kill`: a task inside an SLM prompt is asked to stop and
     * ends once the prompt released what it held (#1636), or is stopped by
     * force if it does not in time (#1641). */
    const int rc = task_kill_deferring(t, gen);
    lua_pushboolean(L, rc == TASK_KILL_OK || rc == TASK_KILL_FORCED);
    return 1;
}

/**
 * slm.task_set_priority(task_id, priority) - Change a task's priority.
 *
 * Priority must be in [0, 7] (TASK_PRIORITY_IDLE..TASK_PRIORITY_CRITICAL).
 * Returns true on success, false on argument errors.
 */
static int l_task_set_priority(lua_State *L) {
    if (!L) return 0;
    lua_Integer task_id = luaL_checkinteger(L, 1);
    lua_Integer prio = luaL_checkinteger(L, 2);

    if (task_id < 0 || prio < 0 || prio > 7) {
        lua_pushboolean(L, 0);
        return 1;
    }

    struct task *t = task_get((uint32_t)task_id);
    if (!t || t->state == TASK_TERMINATED) {
        lua_pushboolean(L, 0);
        return 1;
    }

    task_set_priority(t, (uint8_t)prio);
    lua_pushboolean(L, 1);
    return 1;
}

/**
 * slm.task_pin(task_id, cpu) - Pin a task to a specific CPU.
 *
 * Wraps sched_set_task_affinity. Pass -1 (or `nil`) as the second argument
 * to clear affinity. Returns true on success, false on argument errors or
 * when the affinity was recorded but the task, in transit between two run
 * queues for longer than SCHED_AFFINITY_TRANSIT_US, was not moved.
 */
static int l_task_pin(lua_State *L) {
    if (!L) return 0;
    lua_Integer task_id = luaL_checkinteger(L, 1);
    lua_Integer cpu = luaL_checkinteger(L, 2);

    if (task_id < 0) {
        lua_pushboolean(L, 0);
        return 1;
    }

    struct task *t = task_get((uint32_t)task_id);
    if (!t || t->state == TASK_TERMINATED) {
        lua_pushboolean(L, 0);
        return 1;
    }

    /* Negative -> clear affinity. Positive -> must be a valid cpu id. */
    uint32_t target;
    if (cpu < 0) {
        target = CPU_AFFINITY_ANY;
    } else if (cpu >= (lua_Integer)cpu_count) {
        lua_pushboolean(L, 0);
        return 1;
    } else {
        target = (uint32_t)cpu;
    }

    int rc = sched_set_task_affinity(t, target);
    lua_pushboolean(L, rc == 0);
    return 1;
}

/**
 * slm.task_migrate(task_id, target_cpu) - Move a task to a specific CPU
 *
 * Wraps sched_migrate_task. Returns true on success, false if the task
 * cannot be migrated (unknown id, running, affinity conflict, target out
 * of range) or was in transit between two run queues (a steal, rebalance
 * or wake in flight, sched_migrate_task rc 1): retry. Scripts can poll slm.tasks() to see the CPU assignment
 * change after the migrate.
 */
static int l_task_migrate(lua_State *L) {
    if (!L) return 0;
    lua_Integer task_id = luaL_checkinteger(L, 1);
    lua_Integer target_cpu = luaL_checkinteger(L, 2);

    /* Task IDs are a monotonic uint32_t counter (see next_task_id in
     * kernel/sched/task.c) — NOT bounded by MAX_TASKS, which only
     * sizes the task_table array. Just reject negative values and
     * out-of-range CPUs. task_get() returns NULL for unknown ids.
     * Note: lua_Integer is 32-bit signed here (LUA_32BITS=1) so we
     * cannot compare against UINT32_MAX — it would wrap to -1. */
    if (task_id < 0 ||
        target_cpu < 0 || target_cpu >= (lua_Integer)cpu_count) {
        lua_pushboolean(L, 0);
        return 1;
    }

    struct task *t = task_get((uint32_t)task_id);
    if (!t || t->state == TASK_TERMINATED) {
        lua_pushboolean(L, 0);
        return 1;
    }

    int rc = sched_migrate_task(t, (uint32_t)target_cpu);
    lua_pushboolean(L, rc == 0);
    return 1;
}

/**
 * slm.ai_sched_decision(task_id) - Get the last AI scheduler decision for a task.
 *
 * Returns a table: {core, priority_adj, preempt, raw}. Returns nil when
 *   - CONFIG_AI_SCHEDULER is off
 *   - the task id is unknown or terminated
 *   - the AI policy has not run on this task yet (last_ai_action == -1)
 *
 * priority_adj is 0/1/2 (lower/keep/raise, #1069). preempt is 0/1. raw is the
 * packed action index used inside the AI scheduler for histogram keys.
 */
static int l_ai_sched_decision(lua_State *L) {
    if (!L) return 0;
#if defined(CONFIG_AI_SCHEDULER)
    lua_Integer task_id = luaL_checkinteger(L, 1);
    if (task_id < 0) {
        lua_pushnil(L);
        return 1;
    }

    struct task *t = task_get((uint32_t)task_id);
    if (!t || t->state == TASK_TERMINATED || t->last_ai_action < 0) {
        lua_pushnil(L);
        return 1;
    }

    /* Decode via the canonical ai_decode_action (ai_types.h). Originally
     * inlined here to keep the Lua library isolated from AI headers, but
     * the PR #217 review flagged that as a silent-break hazard if the
     * encoding ever changes — ai_types.h is plain C with no heavy deps
     * so the include is free. */
    struct ai_sched_action act;
    ai_decode_action(t->last_ai_action, &act);

    lua_createtable(L, 0, 4);

    lua_pushinteger(L, (lua_Integer)act.core_assignment);
    lua_setfield(L, -2, "core");

    lua_pushinteger(L, (lua_Integer)act.priority_adj);
    lua_setfield(L, -2, "priority_adj");

    lua_pushinteger(L, (lua_Integer)act.preempt);
    lua_setfield(L, -2, "preempt");

    lua_pushinteger(L, (lua_Integer)t->last_ai_action);
    lua_setfield(L, -2, "raw");
#else
    (void)luaL_checkinteger(L, 1);  /* still validate arg shape */
    lua_pushnil(L);
#endif
    return 1;
}

/* ============================================================================
 * CPU Info Bindings
 * ============================================================================ */

/**
 * slm.cpu_info() - Get per-CPU information
 * Returns table: {online_count, total_count, current_cpu, cpus=[{id, isolated, ticks, schedules}, ...]}
 */
static int l_cpu_info(lua_State *L) {
    if (!L) return 0;

    lua_createtable(L, 0, 4);

    lua_pushinteger(L, (lua_Integer)cpus_online);
    lua_setfield(L, -2, "online_count");

    lua_pushinteger(L, (lua_Integer)cpu_count);
    lua_setfield(L, -2, "total_count");

    /* #313: delegate to the canonical cpu_id(). Inline-asm'ing
     * (mpidr & 0xFF) returned Aff0, which is always 0 on Pi 5. */
    lua_pushinteger(L, (lua_Integer)cpu_id());
    lua_setfield(L, -2, "current_cpu");

    /* Per-CPU array */
    uint32_t n = cpu_count;
    if (n > MAX_CPUS) n = MAX_CPUS;
    lua_createtable(L, (int)n, 0);
    for (uint32_t i = 0; i < n; i++) {
        lua_createtable(L, 0, 4);

        lua_pushinteger(L, (lua_Integer)i);
        lua_setfield(L, -2, "id");

        lua_pushboolean(L, sched_is_core_isolated(i));
        lua_setfield(L, -2, "isolated");

        lua_pushinteger(L, (lua_Integer)sched_diag[i].tick);
        lua_setfield(L, -2, "ticks");

        lua_pushinteger(L, (lua_Integer)sched_diag[i].schedule);
        lua_setfield(L, -2, "schedules");

        lua_rawseti(L, -2, (int)i + 1);
    }
    lua_setfield(L, -2, "cpus");

    return 1;
}

/**
 * slm.term_size() - Get current shell session terminal metadata.
 * Returns table: {cols, rows, term}
 */
static int l_term_size(lua_State *L) {
    if (!L) return 0;
    struct shell_session *s = shell_session_current();
    lua_createtable(L, 0, 3);
    lua_pushinteger(L, (lua_Integer)(s ? s->window_cols : SHELL_DEFAULT_COLS));
    lua_setfield(L, -2, "cols");
    lua_pushinteger(L, (lua_Integer)(s ? s->window_rows : SHELL_DEFAULT_ROWS));
    lua_setfield(L, -2, "rows");
    lua_pushstring(L, (s && s->term_type[0]) ? s->term_type : "");
    lua_setfield(L, -2, "term");
    return 1;
}

/* ============================================================================
 * VMM Stats Bindings (ARM64 only — x86-64 build omits vmm.c)
 * ============================================================================ */

/**
 * slm.vmm_stats() - Get virtual memory statistics
 * Returns table: {l1_tables, l2_tables, blocks_mapped, bytes_mapped}
 * Returns nil on x86-64 (no VMM).
 */
static int l_vmm_stats(lua_State *L) {
    if (!L) return 0;
#if defined(PLATFORM_X86_64)
    lua_pushnil(L);
#else
    struct vmm_stats stats;
    vmm_get_stats(&stats);

    lua_createtable(L, 0, 4);

    lua_pushinteger(L, (lua_Integer)stats.l1_tables);
    lua_setfield(L, -2, "l1_tables");

    lua_pushinteger(L, (lua_Integer)stats.l2_tables);
    lua_setfield(L, -2, "l2_tables");

    lua_pushinteger(L, (lua_Integer)stats.blocks_mapped);
    lua_setfield(L, -2, "blocks_mapped");

    lua_pushinteger(L, (lua_Integer)stats.bytes_mapped);
    lua_setfield(L, -2, "bytes_mapped");
#endif
    return 1;
}

/* ============================================================================
 * IPC Stats Bindings
 * ============================================================================ */

/**
 * slm.ipc_stats() - Get IPC statistics
 * Returns table: {queue_count, buffer_count, msgs_sent, msgs_recv}
 */
static int l_ipc_stats(lua_State *L) {
    if (!L) return 0;
    struct ipc_stats stats;
    ipc_get_stats(&stats);

    lua_createtable(L, 0, 4);

    lua_pushinteger(L, (lua_Integer)stats.queue_count);
    lua_setfield(L, -2, "queue_count");

    lua_pushinteger(L, (lua_Integer)stats.buffer_count);
    lua_setfield(L, -2, "buffer_count");

    lua_pushinteger(L, (lua_Integer)stats.total_msgs_sent);
    lua_setfield(L, -2, "msgs_sent");

    lua_pushinteger(L, (lua_Integer)stats.total_msgs_recv);
    lua_setfield(L, -2, "msgs_recv");

    return 1;
}

/* ============================================================================
 * Eviction Policy Bindings (gated on CONFIG_AI_EVICTION)
 * ============================================================================ */

static int eviction_blob_kind_id(const char *kind)
{
    if (!kind) return 0;
    if (strcmp(kind, "xgboost") == 0) return 1;
    if (strcmp(kind, "mlp") == 0) return 2;
    if (strcmp(kind, "cacheus_config") == 0) return 3;
    return 0;
}

static const char *eviction_blob_state_name(uint16_t state)
{
    switch (state) {
        case 0: return "empty";
        case 1: return "staged";
        case 2: return "active";
        case 3: return "rolled_back";
        default: return "unknown";
    }
}

static void lua_push_eviction_blob_meta(lua_State *L,
                                        const RustEvictionBlobMeta *meta)
{
    lua_createtable(L, 0, 5);

    lua_pushinteger(L, (lua_Integer)meta->version);
    lua_setfield(L, -2, "version");

    lua_pushinteger(L, (lua_Integer)meta->kind_id);
    lua_setfield(L, -2, "kind_id");

    lua_pushinteger(L, (lua_Integer)meta->feature_schema_version);
    lua_setfield(L, -2, "feature_schema_version");

    lua_pushinteger(L, (lua_Integer)meta->payload_len);
    lua_setfield(L, -2, "payload_len");

    lua_pushinteger(L, (lua_Integer)meta->checksum);
    lua_setfield(L, -2, "checksum");
}

#if defined(CONFIG_AI_SCHEDULER)
static int sched_model_kind_id(const char *kind)
{
    if (!kind) return 0;
    if (strcmp(kind, "mlp") == 0) return SCHED_MODEL_KIND_MLP;
    if (strcmp(kind, "ppo") == 0) return SCHED_MODEL_KIND_PPO;
    if (strcmp(kind, "config") == 0) return SCHED_MODEL_KIND_CONFIG;
    if (strcmp(kind, "thresholds") == 0) return SCHED_MODEL_KIND_THRESHOLDS;
    if (strcmp(kind, "rebalance") == 0) return SCHED_MODEL_KIND_REBALANCE;
    if (strcmp(kind, "xgboost") == 0) return SCHED_MODEL_KIND_XGBOOST;
    return 0;
}

static const char *sched_model_state_name(uint16_t state)
{
    switch (state) {
        case SCHED_MODEL_EMPTY: return "empty";
        case SCHED_MODEL_STAGED: return "staged";
        case SCHED_MODEL_ACTIVE: return "active";
        case SCHED_MODEL_ROLLED_BACK: return "rolled_back";
        default: return "unknown";
    }
}

static void lua_push_sched_model_meta(lua_State *L,
                                      const struct sched_model_meta *meta)
{
    lua_createtable(L, 0, 7);

    lua_pushinteger(L, (lua_Integer)meta->version);
    lua_setfield(L, -2, "version");

    lua_pushinteger(L, (lua_Integer)meta->schema_version);
    lua_setfield(L, -2, "schema_version");

    lua_pushinteger(L, (lua_Integer)meta->feature_version);
    lua_setfield(L, -2, "feature_version");

    lua_pushinteger(L, (lua_Integer)meta->action_version);
    lua_setfield(L, -2, "action_version");

    lua_pushinteger(L, (lua_Integer)meta->action_count);
    lua_setfield(L, -2, "action_count");

    lua_pushinteger(L, (lua_Integer)meta->payload_len);
    lua_setfield(L, -2, "payload_len");

    lua_pushinteger(L, (lua_Integer)meta->checksum);
    lua_setfield(L, -2, "checksum");
}

static void lua_push_sched_balance_config(lua_State *L,
                                          const struct sched_runtime_balance_config *cfg)
{
    lua_createtable(L, 0, 5);

    lua_pushinteger(L, (lua_Integer)cfg->enabled);
    lua_setfield(L, -2, "enabled");

    lua_pushinteger(L, (lua_Integer)cfg->min_target_ready);
    lua_setfield(L, -2, "min_target_ready");

    lua_pushinteger(L, (lua_Integer)cfg->min_active_cpus);
    lua_setfield(L, -2, "min_active_cpus");

    lua_pushinteger(L, (lua_Integer)cfg->imbalance_num);
    lua_setfield(L, -2, "imbalance_num");

    lua_pushinteger(L, (lua_Integer)cfg->imbalance_den);
    lua_setfield(L, -2, "imbalance_den");
}

static void lua_push_sched_deadline_thresholds(
    lua_State *L,
    const struct sched_runtime_deadline_thresholds *cfg)
{
    lua_createtable(L, 0, 3);

    lua_pushinteger(L, (lua_Integer)cfg->critical_ns);
    lua_setfield(L, -2, "critical_ns");

    lua_pushinteger(L, (lua_Integer)cfg->high_ns);
    lua_setfield(L, -2, "high_ns");

    lua_pushinteger(L, (lua_Integer)cfg->boost_ns);
    lua_setfield(L, -2, "boost_ns");
}

static void lua_push_sched_rebalance_config(
    lua_State *L,
    const struct sched_runtime_rebalance_config *cfg)
{
    lua_createtable(L, 0, 3);

    lua_pushinteger(L, (lua_Integer)cfg->enabled);
    lua_setfield(L, -2, "enabled");

    lua_pushinteger(L, (lua_Integer)cfg->interval_ticks);
    lua_setfield(L, -2, "interval_ticks");

    lua_pushinteger(L, (lua_Integer)cfg->imbalance_min);
    lua_setfield(L, -2, "imbalance_min");
}
#endif

/**
 * slm.eviction_policy() - Get current eviction policy name
 * Returns string, or nil if eviction is disabled.
 */
static int l_eviction_policy(lua_State *L) {
    if (!L) return 0;
#if defined(CONFIG_AI_EVICTION)
    uint8_t buf[64];
    size_t n = rust_eviction_policy_name(buf, sizeof(buf));
    if (n > 0) {
        lua_pushlstring(L, (const char *)buf, n);
    } else {
        lua_pushnil(L);
    }
#else
    lua_pushnil(L);
#endif
    return 1;
}

/**
 * slm.eviction_set_policy(name) - Switch eviction policy by name
 * Returns true on success, false on failure (unknown name / feature off).
 */
static int l_eviction_set_policy(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);
#if defined(CONFIG_AI_EVICTION)
    int32_t rc = rust_eviction_policy_set((const uint8_t *)name);
    lua_pushboolean(L, rc == 0);
#else
    (void)name;
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * slm.eviction_model_status(kind) - Query runtime blob state for one kind.
 * Returns {kind, state, has_staged, has_active, has_rollback, staged,
 * active, rollback} or nil if eviction is disabled / kind invalid /
 * status unavailable.
 */
static int l_eviction_model_status(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
#if defined(CONFIG_AI_EVICTION)
    int kind_id = eviction_blob_kind_id(kind);
    RustEvictionBlobStatus st;
    if (kind_id == 0 || rust_eviction_blob_status((uint16_t)kind_id, &st) != 0) {
        lua_pushnil(L);
        return 1;
    }

    lua_createtable(L, 0, 8);

    lua_pushstring(L, kind);
    lua_setfield(L, -2, "kind");

    lua_pushstring(L, eviction_blob_state_name(st.state));
    lua_setfield(L, -2, "state");

    lua_pushboolean(L, st.has_staged != 0);
    lua_setfield(L, -2, "has_staged");

    lua_pushboolean(L, st.has_active != 0);
    lua_setfield(L, -2, "has_active");

    lua_pushboolean(L, st.has_rollback != 0);
    lua_setfield(L, -2, "has_rollback");

    if (st.has_staged) {
        lua_push_eviction_blob_meta(L, &st.staged);
        lua_setfield(L, -2, "staged");
    }
    if (st.has_active) {
        lua_push_eviction_blob_meta(L, &st.active);
        lua_setfield(L, -2, "active");
    }
    if (st.has_rollback) {
        lua_push_eviction_blob_meta(L, &st.rollback);
        lua_setfield(L, -2, "rollback");
    }
#else
    (void)kind;
    lua_pushnil(L);
#endif
    return 1;
}

/**
 * slm.eviction_model_load(kind, path) - Read and stage a runtime blob.
 * Returns true on success, false on any error.
 */
static int l_eviction_model_load(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
    const char *path = luaL_checkstring(L, 2);
#if defined(CONFIG_AI_EVICTION)
    int kind_id = eviction_blob_kind_id(kind);
    if (kind_id == 0) {
        lua_pushboolean(L, 0);
        return 1;
    }

    char resolved[VFS_MAX_PATH];
    if (shell_resolve_path(path, resolved, sizeof(resolved)) < 0) {
        lua_pushboolean(L, 0);
        return 1;
    }

    struct vfs_entry_info info;
    if (vfs_stat_path(resolved, &info) != 0 || info.type != 0 || info.size == 0) {
        lua_pushboolean(L, 0);
        return 1;
    }

    size_t pages_needed = (info.size + 4095) / 4096;
    uint8_t *buf = (uint8_t *)pmm_alloc_pages(pages_needed);
    if (!buf) {
        lua_pushboolean(L, 0);
        return 1;
    }

    int bytes_read = vfs_read_path(resolved, (char *)buf, info.size, 0);
    if (bytes_read <= 0) {
        pmm_free_pages(buf, pages_needed);
        lua_pushboolean(L, 0);
        return 1;
    }

    int rc = rust_eviction_blob_stage((uint16_t)kind_id, buf, (size_t)bytes_read);
    pmm_free_pages(buf, pages_needed);
    lua_pushboolean(L, rc == 0);
#else
    (void)kind;
    (void)path;
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * slm.eviction_model_activate(kind) - Promote staged runtime blob.
 */
static int l_eviction_model_activate(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
#if defined(CONFIG_AI_EVICTION)
    int kind_id = eviction_blob_kind_id(kind);
    lua_pushboolean(L, kind_id != 0 &&
                       rust_eviction_blob_activate((uint16_t)kind_id) == 0);
#else
    (void)kind;
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * slm.eviction_model_rollback(kind) - Roll back to prior runtime blob.
 */
static int l_eviction_model_rollback(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
#if defined(CONFIG_AI_EVICTION)
    int kind_id = eviction_blob_kind_id(kind);
    lua_pushboolean(L, kind_id != 0 &&
                       rust_eviction_blob_rollback((uint16_t)kind_id) == 0);
#else
    (void)kind;
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * slm.eviction_model_clear(kind) - Clear staged/active/rollback slots.
 */
static int l_eviction_model_clear(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
#if defined(CONFIG_AI_EVICTION)
    int kind_id = eviction_blob_kind_id(kind);
    lua_pushboolean(L, kind_id != 0 &&
                       rust_eviction_blob_clear((uint16_t)kind_id) == 0);
#else
    (void)kind;
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * slm.sched_model_status(kind) - Query runtime scheduler blob state.
 * Returns {kind, state, has_staged, has_active, has_rollback, staged,
 * active, rollback} or nil if unavailable / kind invalid.
 */
static int l_sched_model_status(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
#if defined(CONFIG_AI_SCHEDULER)
    int kind_id = sched_model_kind_id(kind);
    struct sched_model_status st;
    struct sched_runtime_balance_config cfg;
    struct sched_runtime_deadline_thresholds thresholds;
    struct sched_runtime_rebalance_config rebalance;
    if (kind_id == 0 || sched_model_status((uint16_t)kind_id, &st) != 0) {
        lua_pushnil(L);
        return 1;
    }

    lua_createtable(L, 0, 8);

    lua_pushstring(L, kind);
    lua_setfield(L, -2, "kind");

    lua_pushstring(L, sched_model_state_name(st.state));
    lua_setfield(L, -2, "state");

    lua_pushboolean(L, st.has_staged != 0);
    lua_setfield(L, -2, "has_staged");

    lua_pushboolean(L, st.has_active != 0);
    lua_setfield(L, -2, "has_active");

    lua_pushboolean(L, st.has_rollback != 0);
    lua_setfield(L, -2, "has_rollback");

    if (st.has_staged) {
        lua_push_sched_model_meta(L, &st.staged);
        lua_setfield(L, -2, "staged");
    }
    if (st.has_active) {
        lua_push_sched_model_meta(L, &st.active);
        lua_setfield(L, -2, "active");
    }
    if (st.has_rollback) {
        lua_push_sched_model_meta(L, &st.rollback);
        lua_setfield(L, -2, "rollback");
    }
    if (kind_id == SCHED_MODEL_KIND_CONFIG &&
        sched_runtime_balance_config_snapshot(&cfg) == 0) {
        lua_push_sched_balance_config(L, &cfg);
        lua_setfield(L, -2, "config");
    }
    if (kind_id == SCHED_MODEL_KIND_THRESHOLDS &&
        sched_runtime_deadline_thresholds_snapshot(&thresholds) == 0) {
        lua_push_sched_deadline_thresholds(L, &thresholds);
        lua_setfield(L, -2, "thresholds");
    }
    if (kind_id == SCHED_MODEL_KIND_REBALANCE &&
        sched_runtime_rebalance_config_snapshot(&rebalance) == 0) {
        lua_push_sched_rebalance_config(L, &rebalance);
        lua_setfield(L, -2, "rebalance");
    }
#else
    (void)kind;
    lua_pushnil(L);
#endif
    return 1;
}

/**
 * slm.sched_model_load(kind, path) - Read and stage a scheduler runtime blob.
 */
static int l_sched_model_load(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
    const char *path = luaL_checkstring(L, 2);
#if defined(CONFIG_AI_SCHEDULER)
    int kind_id = sched_model_kind_id(kind);
    if (kind_id == 0) {
        lua_pushboolean(L, 0);
        return 1;
    }

    char resolved[VFS_MAX_PATH];
    if (shell_resolve_path(path, resolved, sizeof(resolved)) < 0) {
        lua_pushboolean(L, 0);
        return 1;
    }

    struct vfs_entry_info info;
    if (vfs_stat_path(resolved, &info) != 0 || info.type != 0 || info.size == 0) {
        lua_pushboolean(L, 0);
        return 1;
    }

    size_t pages_needed = (info.size + 4095) / 4096;
    uint8_t *buf = (uint8_t *)pmm_alloc_pages(pages_needed);
    if (!buf) {
        lua_pushboolean(L, 0);
        return 1;
    }

    int bytes_read = vfs_read_path(resolved, (char *)buf, info.size, 0);
    if (bytes_read <= 0) {
        pmm_free_pages(buf, pages_needed);
        lua_pushboolean(L, 0);
        return 1;
    }

    int rc = sched_model_stage_blob((uint16_t)kind_id, buf, (size_t)bytes_read);
    pmm_free_pages(buf, pages_needed);
    lua_pushboolean(L, rc == 0);
#else
    (void)kind;
    (void)path;
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * slm.sched_model_activate(kind) - Promote staged scheduler runtime blob.
 */
static int l_sched_model_activate(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
#if defined(CONFIG_AI_SCHEDULER)
    int kind_id = sched_model_kind_id(kind);
    lua_pushboolean(L, kind_id != 0 &&
                       sched_model_activate((uint16_t)kind_id) == 0);
#else
    (void)kind;
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * slm.sched_model_rollback(kind) - Roll back to prior scheduler runtime blob.
 */
static int l_sched_model_rollback(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
#if defined(CONFIG_AI_SCHEDULER)
    int kind_id = sched_model_kind_id(kind);
    lua_pushboolean(L, kind_id != 0 &&
                       sched_model_rollback((uint16_t)kind_id) == 0);
#else
    (void)kind;
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * slm.sched_model_clear(kind) - Clear scheduler staged/active/rollback slots.
 */
static int l_sched_model_clear(lua_State *L) {
    if (!L) return 0;
    const char *kind = luaL_checkstring(L, 1);
#if defined(CONFIG_AI_SCHEDULER)
    int kind_id = sched_model_kind_id(kind);
    lua_pushboolean(L, kind_id != 0 &&
                       sched_model_clear((uint16_t)kind_id) == 0);
#else
    (void)kind;
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * slm.eviction_stats() - Get eviction statistics
 * Returns table with {policy, enabled, weight_evictions, workspace_evictions,
 *                     weight_allocated/total, workspace_allocated/total,
 *                     snapshot_candidates, expert_weights_bp}
 * Returns nil if eviction feature is disabled.
 */
static int l_eviction_stats(lua_State *L) {
    if (!L) return 0;
#if defined(CONFIG_AI_EVICTION)
    RustEvictionStats stats;
    int32_t rc = rust_eviction_get_stats(&stats);
    if (rc != 0) {
        lua_pushnil(L);
        return 1;
    }

    lua_createtable(L, 0, 10);

    lua_pushboolean(L, stats.feature_enabled);
    lua_setfield(L, -2, "enabled");

    /* Policy name */
    uint8_t pbuf[64];
    size_t pn = rust_eviction_policy_name(pbuf, sizeof(pbuf));
    if (pn > 0) {
        lua_pushlstring(L, (const char *)pbuf, pn);
    } else {
        lua_pushstring(L, "unknown");
    }
    lua_setfield(L, -2, "policy");

    lua_pushinteger(L, (lua_Integer)stats.weight_evictions);
    lua_setfield(L, -2, "weight_evictions");

    lua_pushinteger(L, (lua_Integer)stats.workspace_evictions);
    lua_setfield(L, -2, "workspace_evictions");

    lua_pushinteger(L, (lua_Integer)stats.weight_allocated);
    lua_setfield(L, -2, "weight_allocated");

    lua_pushinteger(L, (lua_Integer)stats.weight_total);
    lua_setfield(L, -2, "weight_total");

    lua_pushinteger(L, (lua_Integer)stats.workspace_allocated);
    lua_setfield(L, -2, "workspace_allocated");

    lua_pushinteger(L, (lua_Integer)stats.workspace_total);
    lua_setfield(L, -2, "workspace_total");

    lua_pushinteger(L, (lua_Integer)stats.snapshot_candidates);
    lua_setfield(L, -2, "snapshot_candidates");

    /* CACHEUS expert weights (basis points: 0..10000) */
    if (stats.cacheus_expert_count > 0) {
        uint32_t n = stats.cacheus_expert_count;
        if (n > 5) n = 5;
        lua_createtable(L, (int)n, 0);
        for (uint32_t i = 0; i < n; i++) {
            lua_pushinteger(L, (lua_Integer)stats.expert_weights_bp[i]);
            lua_rawseti(L, -2, (int)i + 1);
        }
        lua_setfield(L, -2, "expert_weights_bp");
    }
#else
    lua_pushnil(L);
#endif
    return 1;
}

/* ============================================================================
 * Extended Model Bindings
 * ============================================================================ */

/**
 * slm.model_list() - List all loaded models
 * Returns array of tables: {{index, name, format, params, weight_size, nodes}, ...}
 */
static int l_model_list(lua_State *L) {
    if (!L) return 0;
    lua_newtable(L);

    int idx = 1;
    /* Registry has 8 slots; skip invalid ones. Same loop bound as the
     * `model list` shell handler in shell_exec.c. */
    for (uint32_t i = 0; i < 8; i++) {
        RustModelInfo info;
        if (rust_model_get_info(i, &info) != 0) continue;

        lua_createtable(L, 0, 6);

        lua_pushinteger(L, (lua_Integer)i);
        lua_setfield(L, -2, "index");

        lua_pushstring(L, (const char *)info.name);
        lua_setfield(L, -2, "name");

        const char *fmt;
        switch (info.format) {
            case 0: fmt = "GGUF"; break;
            case 1: fmt = "ONNX"; break;
            case 2: fmt = "Raw"; break;
            default: fmt = "unknown"; break;
        }
        lua_pushstring(L, fmt);
        lua_setfield(L, -2, "format");

        lua_pushinteger(L, (lua_Integer)info.param_count);
        lua_setfield(L, -2, "params");

        lua_pushinteger(L, (lua_Integer)info.weight_size);
        lua_setfield(L, -2, "weight_size");

        lua_pushinteger(L, (lua_Integer)info.node_count);
        lua_setfield(L, -2, "nodes");

        lua_rawseti(L, -2, idx++);
    }

    return 1;
}

/**
 * slm.model_info(index) - Get detailed info for one model
 * Returns table or nil if index invalid.
 */
static int l_model_info(lua_State *L) {
    if (!L) return 0;
    int idx = (int)luaL_checkinteger(L, 1);

    RustModelInfo info;
    if (rust_model_get_info((uint32_t)idx, &info) != 0) {
        lua_pushnil(L);
        return 1;
    }

    lua_createtable(L, 0, 9);

    lua_pushinteger(L, (lua_Integer)idx);
    lua_setfield(L, -2, "index");

    lua_pushstring(L, (const char *)info.name);
    lua_setfield(L, -2, "name");

    const char *fmt;
    switch (info.format) {
        case 0: fmt = "GGUF"; break;
        case 1: fmt = "ONNX"; break;
        case 2: fmt = "Raw"; break;
        default: fmt = "unknown"; break;
    }
    lua_pushstring(L, fmt);
    lua_setfield(L, -2, "format");

    lua_pushinteger(L, (lua_Integer)info.param_count);
    lua_setfield(L, -2, "params");

    lua_pushinteger(L, (lua_Integer)info.weight_size);
    lua_setfield(L, -2, "weight_size");

    lua_pushinteger(L, (lua_Integer)info.workspace_size);
    lua_setfield(L, -2, "workspace_size");

    lua_pushinteger(L, (lua_Integer)info.node_count);
    lua_setfield(L, -2, "nodes");

    lua_pushinteger(L, (lua_Integer)info.input_count);
    lua_setfield(L, -2, "inputs");

    lua_pushinteger(L, (lua_Integer)info.output_count);
    lua_setfield(L, -2, "outputs");

    return 1;
}

/**
 * slm.model_bench(index, iterations) - Run inference benchmark
 * Results are printed to UART. Returns 0 on success, -1 on error.
 */
static int l_model_bench(lua_State *L) {
    if (!L) return 0;
    int idx = (int)luaL_checkinteger(L, 1);
    int iters = (int)luaL_optinteger(L, 2, 10);
    if (iters < 1) iters = 1;
    int rc = rust_infer_bench((uint32_t)idx, (uint32_t)iters);
    lua_pushinteger(L, rc);
    return 1;
}

/* The optional model name in argument `arg`, or NULL. A name longer than the
 * registry keeps (127 characters) is a Lua error, not a shorter name. Call it
 * before allocating anything: an error does not return. */
static const char *model_name_opt(lua_State *L, int arg)
{
    size_t len = 0;
    const char *name = luaL_optlstring(L, arg, NULL, &len);
    luaL_argcheck(L, len < VFS_MAX_PATH, arg, "model name too long (at most 127 characters)");
    return name;
}

/**
 * slm.model_load(path [, name]) - Load an ONNX model from the VFS.
 *
 * Mirrors the `model load <path>` shell command (kernel/src/shell_sys.c)
 * so scripts can exercise the eviction demo with different models. If
 * `name` is omitted the model name is derived from the filename
 * (last path component, extension stripped).
 *
 * Returns the registry index (>=0) on success, -2 if the model keeps
 * weights in a separate file, -1 on any other failure (path too long,
 * file not found, not a file, empty, out of memory, ONNX parse error).
 * If the loader refused the file, a second value says why, for example
 * "weights take 3.1 MB, the limit is 2 MB per model".
 * The file buffer is freed before return regardless of success —
 * rust_model_load copies into its own registry storage.
 */
static int l_model_load(lua_State *L) {
    if (!L) return 0;
    const char *path = luaL_checkstring(L, 1);
    const char *name = model_name_opt(L, 2);

    char resolved[VFS_MAX_PATH];
    if (shell_resolve_path(path, resolved, sizeof(resolved)) < 0) {
        lua_pushinteger(L, -1);
        return 1;
    }

    struct vfs_entry_info info;
    if (vfs_stat_path(resolved, &info) != 0 || info.type != 0 || info.size == 0) {
        lua_pushinteger(L, -1);
        return 1;
    }

    size_t pages_needed = (info.size + 4095) / 4096;
    uint8_t *buf = (uint8_t *)pmm_alloc_pages(pages_needed);
    if (!buf) {
        lua_pushinteger(L, -1);
        return 1;
    }

    int bytes_read = vfs_read_path(resolved, (char *)buf, info.size, 0);
    if (bytes_read <= 0) {
        pmm_free_pages(buf, pages_needed);
        lua_pushinteger(L, -1);
        return 1;
    }

    /* Derive model name: explicit arg 2 wins; otherwise use the
     * last path component, extension stripped (matches shell's
     * `model load` behavior). */
    char derived[VFS_MAX_PATH];
    if (!name) {
        const char *base = resolved;
        for (const char *p = resolved; *p; p++) {
            if (*p == '/') {
                base = p + 1;
            }
        }
        size_t n = 0;
        for (const char *p = base; *p && *p != '.'; p++) {      /* fits: part of `resolved` */
            derived[n++] = *p;
        }
        derived[n] = '\0';
        name = derived;
    }

    int result = rust_model_load(name, buf, (size_t)bytes_read);
    char why[MODEL_LOAD_FAILURE_LEN] = "";
    if (result < 0) {
        rust_model_load_failure(buf, (size_t)bytes_read, why, sizeof(why));
    }
    pmm_free_pages(buf, pages_needed);

    lua_pushinteger(L, result);
    if (result < 0) {
        lua_pushstring(L, why);
        return 2;
    }
    return 1;
}

/**
 * slm.model_swap(index, path [, name]) - Atomically swap a loaded
 * model's weights with a new ONNX file.
 *
 * Mirrors the `model swap <name|idx> <path>` shell command. In-flight
 * inferences continue to read the OLD weights via a refcount lease;
 * subsequent inferences see the NEW weights.
 *
 * Args:
 *   index : registry slot to replace (integer)
 *   path  : ONNX file path on the VFS (string)
 *   name  : optional new model name; if omitted derives from filename
 *
 * Returns:
 *    0  on success
 *   -1  invalid argument / path resolution / read / oom
 *   -2  slot empty
 *   -3  backend does not support swap (Hailo CCW; tracked in #532)
 *   -4  parse / alloc failure
 *   -5  the new model keeps weights in a separate file
 * With -4 and -5 a second value says why, as for slm.model_load.
 */
static int l_model_swap(lua_State *L) {
    if (!L) return 0;
    lua_Integer raw_idx = luaL_checkinteger(L, 1);
    if (raw_idx < 0 || raw_idx > 0x7FFFFFFF) {
        lua_pushinteger(L, -1);
        return 1;
    }
    uint32_t idx = (uint32_t)raw_idx;
    const char *path = luaL_checkstring(L, 2);
    const char *name = model_name_opt(L, 3);

    char resolved[VFS_MAX_PATH];
    if (shell_resolve_path(path, resolved, sizeof(resolved)) < 0) {
        lua_pushinteger(L, -1);
        return 1;
    }

    struct vfs_entry_info info;
    if (vfs_stat_path(resolved, &info) != 0 || info.type != 0 || info.size == 0) {
        lua_pushinteger(L, -1);
        return 1;
    }

    size_t pages_needed = (info.size + 4095) / 4096;
    uint8_t *buf = (uint8_t *)pmm_alloc_pages(pages_needed);
    if (!buf) {
        lua_pushinteger(L, -1);
        return 1;
    }

    int bytes_read = vfs_read_path(resolved, (char *)buf, info.size, 0);
    if (bytes_read <= 0) {
        pmm_free_pages(buf, pages_needed);
        lua_pushinteger(L, -1);
        return 1;
    }

    char derived[VFS_MAX_PATH];
    if (!name) {
        const char *base = resolved;
        for (const char *p = resolved; *p; p++) {
            if (*p == '/') {
                base = p + 1;
            }
        }
        size_t n = 0;
        for (const char *p = base; *p && *p != '.'; p++) {      /* fits: part of `resolved` */
            derived[n++] = *p;
        }
        derived[n] = '\0';
        name = derived;
    }

    int rc = rust_model_swap(idx, name, buf, (size_t)bytes_read);
    bool refused = rc == -4 || rc == -5;
    char why[MODEL_LOAD_FAILURE_LEN] = "";
    if (refused) {
        rust_model_load_failure(buf, (size_t)bytes_read, why, sizeof(why));
    }
    pmm_free_pages(buf, pages_needed);

    lua_pushinteger(L, rc);
    if (refused) {
        lua_pushstring(L, why);
        return 2;
    }
    return 1;
}

/**
 * slm.infer_stats() - Get inference performance statistics
 * Returns table: {total, total_ns, min_ns, max_ns, last_ns, errors}
 * Returns nil on error (e.g., stats unavailable).
 */
static int l_infer_stats(lua_State *L) {
    if (!L) return 0;
    RustInferStats stats;
    int rc = rust_infer_stats(&stats);
    if (rc != 0) {
        lua_pushnil(L);
        return 1;
    }

    lua_createtable(L, 0, 6);

    lua_pushinteger(L, (lua_Integer)stats.total_inferences);
    lua_setfield(L, -2, "total");

    lua_pushinteger(L, (lua_Integer)stats.total_time_ns);
    lua_setfield(L, -2, "total_ns");

    lua_pushinteger(L, (lua_Integer)stats.min_time_ns);
    lua_setfield(L, -2, "min_ns");

    lua_pushinteger(L, (lua_Integer)stats.max_time_ns);
    lua_setfield(L, -2, "max_ns");

    lua_pushinteger(L, (lua_Integer)stats.last_time_ns);
    lua_setfield(L, -2, "last_ns");

    lua_pushinteger(L, (lua_Integer)stats.errors);
    lua_setfield(L, -2, "errors");

    return 1;
}

/**
 * slm.infer_batch_status() — Read-only snapshot of the dynamic-batching
 * dispatcher (#860). Returns table:
 *   {enabled, batch_size, timeout_us, queue_depth,
 *    total_submitted, completed, failed,
 *    batches_dispatched, batches_full, batches_timeout,
 *    bypassed_deadline, singleton_dispatches}
 *
 * Returns nil on error.
 */
static int l_infer_batch_status(lua_State *L) {
    if (!L) return 0;
    RustBatchStatus s;
    if (rust_infer_batch_status(&s) != 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 12);
    lua_pushboolean(L, s.enabled != 0);  lua_setfield(L, -2, "enabled");
    lua_pushinteger(L, (lua_Integer)s.batch_size);
    lua_setfield(L, -2, "batch_size");
    lua_pushinteger(L, (lua_Integer)s.timeout_us);
    lua_setfield(L, -2, "timeout_us");
    lua_pushinteger(L, (lua_Integer)s.queue_depth);
    lua_setfield(L, -2, "queue_depth");
    lua_pushinteger(L, (lua_Integer)s.total_submitted);
    lua_setfield(L, -2, "total_submitted");
    lua_pushinteger(L, (lua_Integer)s.completed);
    lua_setfield(L, -2, "completed");
    lua_pushinteger(L, (lua_Integer)s.failed);
    lua_setfield(L, -2, "failed");
    lua_pushinteger(L, (lua_Integer)s.batches_dispatched);
    lua_setfield(L, -2, "batches_dispatched");
    lua_pushinteger(L, (lua_Integer)s.batches_full);
    lua_setfield(L, -2, "batches_full");
    lua_pushinteger(L, (lua_Integer)s.batches_timeout);
    lua_setfield(L, -2, "batches_timeout");
    lua_pushinteger(L, (lua_Integer)s.bypassed_deadline);
    lua_setfield(L, -2, "bypassed_deadline");
    lua_pushinteger(L, (lua_Integer)s.singleton_dispatches);
    lua_setfield(L, -2, "singleton_dispatches");
    return 1;
}

/**
 * slm.infer_batch_mode("on"|"off") — admin toggle for batched
 * dispatch. Returns the resulting mode as a boolean.
 */
static int l_infer_batch_mode(lua_State *L) {
    if (!L) return 0;
    const char *arg = luaL_checkstring(L, 1);
    int on = 0;
    if (strcmp(arg, "on") == 0) {
        on = 1;
    } else if (strcmp(arg, "off") != 0) {
        return luaL_error(L, "infer_batch_mode: argument must be 'on' or 'off'");
    }
    rust_infer_batch_set_mode(on);
    lua_pushboolean(L, rust_infer_batch_get_mode() != 0);
    return 1;
}

/**
 * slm.infer_batch_config({size=N, timeout_us=T}) — configure batch
 * threshold and partial-batch timeout. Out-of-range values clamp to
 * the nearest accepted bound: size to [1, 32], timeout_us to
 * [100, 100000]. Returns the applied table.
 */
static int l_infer_batch_config(lua_State *L) {
    if (!L) return 0;
    luaL_checktype(L, 1, LUA_TTABLE);

    lua_getfield(L, 1, "size");
    lua_Integer size = luaL_optinteger(L, -1, 0);
    lua_pop(L, 1);

    lua_getfield(L, 1, "timeout_us");
    lua_Integer timeout = luaL_optinteger(L, -1, 0);
    lua_pop(L, 1);

    /* Reject out-of-range values explicitly so callers don't end up
     * silently truncated through the uint32_t cast below. The FFI
     * still clamps internally, but a 5e10 value at the script layer
     * is almost certainly a typo. 0 = keep current. */
    if (size < 0 || size > 32) {
        return luaL_error(L,
            "infer_batch_config: size must be 0..32 (0 = keep current)");
    }
    if (timeout < 0 || timeout > 100000) {
        return luaL_error(L,
            "infer_batch_config: timeout_us must be 0..100000 (0 = keep current)");
    }

    /* Read current config; only overwrite fields the caller supplied. */
    RustBatchStatus cur;
    rust_infer_batch_status(&cur);
    uint32_t new_size = (size > 0) ? (uint32_t)size : cur.batch_size;
    uint32_t new_timeout = (timeout > 0) ? (uint32_t)timeout : cur.timeout_us;
    rust_infer_batch_set_config(new_size, new_timeout);

    RustBatchStatus after;
    rust_infer_batch_status(&after);
    lua_createtable(L, 0, 2);
    lua_pushinteger(L, (lua_Integer)after.batch_size);
    lua_setfield(L, -2, "size");
    lua_pushinteger(L, (lua_Integer)after.timeout_us);
    lua_setfield(L, -2, "timeout_us");
    return 1;
}

/**
 * slm.infer_stress(N, iters) — spawn N concurrent task workers, each
 * running `iters` MNIST inferences against the batched dispatcher.
 * Returns a table with the aggregated stress result, or nil on error.
 *
 *   {n_workers, iters_per_worker, success, errors,
 *    wall_us, min_us, avg_us, max_us, req_per_s,
 *    batches_dispatched, batches_full, batches_timeout,
 *    bypassed_deadline, singleton_dispatches}
 */
static int l_infer_stress(lua_State *L) {
    if (!L) return 0;
    lua_Integer n = luaL_checkinteger(L, 1);
    lua_Integer iters = luaL_optinteger(L, 2, 50);
    if (n <= 0 || n > 32 || iters <= 0 || iters > 100000) {
        return luaL_error(L, "infer_stress: N must be 1..32, iters 1..100000");
    }
    RustStressResult r;
    int32_t rc = rust_infer_stress_run((uint32_t)n, (uint32_t)iters, &r);
    if (rc != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, rc);
        return 2;
    }

    lua_Integer success = (lua_Integer)r.success_count;
    lua_Integer wall_us = (lua_Integer)(r.wall_ns / 1000);
    lua_Integer avg_us = (success > 0)
        ? (lua_Integer)((r.total_lat_ns / (uint64_t)success) / 1000)
        : 0;
    lua_Integer req_per_s = (r.wall_ns > 0)
        ? (lua_Integer)((r.success_count * 1000000000ULL) / r.wall_ns)
        : 0;

    lua_createtable(L, 0, 14);
    lua_pushinteger(L, (lua_Integer)r.n_workers);
    lua_setfield(L, -2, "n_workers");
    lua_pushinteger(L, (lua_Integer)r.iters_per_worker);
    lua_setfield(L, -2, "iters_per_worker");
    lua_pushinteger(L, success);
    lua_setfield(L, -2, "success");
    lua_pushinteger(L, (lua_Integer)r.error_count);
    lua_setfield(L, -2, "errors");
    lua_pushinteger(L, wall_us);
    lua_setfield(L, -2, "wall_us");
    lua_pushinteger(L, (lua_Integer)(r.min_lat_ns / 1000));
    lua_setfield(L, -2, "min_us");
    lua_pushinteger(L, avg_us);
    lua_setfield(L, -2, "avg_us");
    lua_pushinteger(L, (lua_Integer)(r.max_lat_ns / 1000));
    lua_setfield(L, -2, "max_us");
    lua_pushinteger(L, req_per_s);
    lua_setfield(L, -2, "req_per_s");
    lua_pushinteger(L, (lua_Integer)r.batches_dispatched);
    lua_setfield(L, -2, "batches_dispatched");
    lua_pushinteger(L, (lua_Integer)r.batches_full);
    lua_setfield(L, -2, "batches_full");
    lua_pushinteger(L, (lua_Integer)r.batches_timeout);
    lua_setfield(L, -2, "batches_timeout");
    lua_pushinteger(L, (lua_Integer)r.bypassed_deadline);
    lua_setfield(L, -2, "bypassed_deadline");
    lua_pushinteger(L, (lua_Integer)r.singleton_dispatches);
    lua_setfield(L, -2, "singleton_dispatches");
    /* Surface the partial-spawn case explicitly — `n_workers` already
     * reflects the actual count, but a boolean field is easier for
     * Lua callers to assert on. */
    lua_pushboolean(L, r.n_workers < (uint32_t)n);
    lua_setfield(L, -2, "partial_spawn");
    return 1;
}

/**
 * slm.gpu_status() - Get GPU subsystem status
 * Returns table: {available, name, device, compute_ready, unified_memory, memory_size}
 */
static int l_gpu_status(lua_State *L) {
    if (!L) return 0;

    int avail = slm_gpu_available();

    lua_createtable(L, 0, 6);

    lua_pushboolean(L, avail);
    lua_setfield(L, -2, "available");

    if (avail) {
        RustGpuInfo info;
        if (slm_gpu_get_info(&info) == 0) {
            lua_pushstring(L, (const char *)info.name);
            lua_setfield(L, -2, "name");

            lua_pushstring(L, (const char *)info.device);
            lua_setfield(L, -2, "device");

            lua_pushboolean(L, info.compute_ready);
            lua_setfield(L, -2, "compute_ready");

            lua_pushboolean(L, info.unified_memory);
            lua_setfield(L, -2, "unified_memory");

            lua_pushinteger(L, (lua_Integer)info.memory_size);
            lua_setfield(L, -2, "memory_size");
        }
    }

    return 1;
}

/* ============================================================================
 * Shell Integration Bindings
 * ============================================================================ */

/**
 * slm.read_line() - Read one line from the shell's UART input.
 *
 * Blocks until the user presses Enter (or Ctrl+C, which yields an empty line).
 * Returns the line as a string with the trailing newline stripped.
 *
 * Used by interactive Lua scripts (menus, prompts) so they can read user
 * input without each script reimplementing line editing.
 *
 * Under `lua-admin` the wait releases the shell mutation lock, like the REPL:
 * a prompt must not hold it against other sessions, and a holder boosted by
 * a waiter must not poll ahead of the IDLE tasks on its CPU (#1103).
 */
static int l_read_line(lua_State *L) {
    if (!L) return 0;
    /* Drain pending msg_subscribe callbacks before blocking on UART (#207)
     * so scripts that wait at a menu prompt still see their subscribers. */
    lua_msg_drain(L);
    char buf[SHELL_MAX_LINE];
    int n = shell_read_line(buf, (int)sizeof(buf));
    if (n < 0) {
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, buf, (size_t)n);
    }
    return 1;
}

/**
 * slm.try_getc() - Read one input character without blocking.
 *
 * Returns a one-byte Lua string when input is available, or nil when the
 * current shell session has no pending character. Raises "session closed"
 * when the client is gone and everything it sent has been read (#1695).
 */
static int l_try_getc(lua_State *L) {
    if (!L) return 0;
    lua_msg_drain(L);
    /* In this order: the last bytes can arrive just before the close. */
    const bool closed = shell_session_closed();
    int ch = shell_try_getc();
    if (ch < 0) {
        if (closed) {
            return luaL_error(L, "session closed");
        }
        lua_pushnil(L);
    } else {
        char c = (char)ch;
        lua_pushlstring(L, &c, 1);
    }
    return 1;
}

/**
 * slm.shell_exec(cmd) - Run a shell command string and return its exit code.
 *
 * Dispatches `cmd` through the same parser the shell REPL uses, so anything
 * the user could type (e.g. "bench smp", "tasks", "run hello") works from
 * Lua. Output goes to UART as it normally would. Returns the command's
 * integer return value, or -1 if the command was not found / line too long.
 *
 * Validates the command length at the binding boundary so a too-long input
 * raises a clean Lua error (with arg position) instead of falling through
 * to shell_execute's UART warning.
 */
static int l_shell_exec(lua_State *L) {
    if (!L) return 0;
    size_t len;
    const char *cmd = luaL_checklstring(L, 1, &len);
    luaL_argcheck(L, len < SHELL_MAX_LINE, 1,
                  "command exceeds SHELL_MAX_LINE");
    int rc = shell_execute(cmd);
    lua_pushinteger(L, rc);
    return 1;
}

#if defined(ENABLE_NETWORKING)
/* ============================================================================
 * slm.telnetd_* — Phase 3 Lua bindings for the TCP shell daemon
 *
 * Flat namespace (slm.telnetd_start, slm.telnetd_stop, ...) to match
 * the project's existing slm.component_* / slm.msg_* / slm.sched_*
 * pattern. The plan (§3.4) shows a nested slm.telnetd.{start,stop,...}
 * form; flattening is a deliberate deviation to keep Lua convention
 * consistent across the bindings.
 * ============================================================================ */

/**
 * slm.telnetd_start([port]) — bring the listener up.
 * Returns 0 on success, negative on failure.
 */
static int l_telnetd_start(lua_State *L) {
    if (!L) return 0;
    int port = luaL_optinteger(L, 1, 2323);
    if (port < 1 || port > 65535) {
        return luaL_argerror(L, 1, "port must be 1..65535");
    }
    if (!net_is_up()) {
        if (net_init() != 0) {
            lua_pushinteger(L, -1);
            return 1;
        }
    }
    int rc = tcp_shell_server_start((uint16_t)port);
    lua_pushinteger(L, rc);
    return 1;
}

/**
 * slm.telnetd_stop() — stop accepting new connections.
 * Returns true if the listener was running, false if already stopped.
 */
static int l_telnetd_stop(lua_State *L) {
    if (!L) return 0;
    bool was_running = tcp_shell_server_running();
    if (was_running) {
        tcp_shell_server_stop();
    }
    lua_pushboolean(L, was_running);
    return 1;
}

/**
 * slm.telnetd_status() — returns a table with daemon state.
 *   { running, port, accepted, active, max }
 */
static int l_telnetd_status(lua_State *L) {
    if (!L) return 0;
    lua_newtable(L);

    lua_pushboolean(L, tcp_shell_server_running());
    lua_setfield(L, -2, "running");

    lua_pushinteger(L, (lua_Integer)tcp_shell_server_port());
    lua_setfield(L, -2, "port");

    lua_pushinteger(L, (lua_Integer)tcp_shell_server_accepted());
    lua_setfield(L, -2, "accepted");

    lua_pushinteger(L, (lua_Integer)shell_io_tcp_active_count());
    lua_setfield(L, -2, "active");

    lua_pushinteger(L, (lua_Integer)MAX_TCP_SHELL_SESSIONS);
    lua_setfield(L, -2, "max");

    return 1;
}

/* Closure over the lua_State so the foreach visitor can push into it. */
struct telnetd_sessions_ctx {
    lua_State *L;
    int        idx;   /* next Lua array index */
};

static bool telnetd_sessions_visitor(const struct tcp_session_info *info, void *c) {
    struct telnetd_sessions_ctx *sc = c;
    lua_State *L = sc->L;

    lua_newtable(L);

    lua_pushinteger(L, (lua_Integer)info->session_id);
    lua_setfield(L, -2, "id");

    lua_pushinteger(L, (lua_Integer)info->peer_ip);
    lua_setfield(L, -2, "peer_ip");

    lua_pushinteger(L, (lua_Integer)info->peer_port);
    lua_setfield(L, -2, "peer_port");

    lua_pushinteger(L, (lua_Integer)info->connected_at);
    lua_setfield(L, -2, "connected_at");

    lua_rawseti(L, -2, sc->idx++);
    return true;
}

/**
 * slm.telnetd_sessions() — returns an array of per-session tables.
 *   { { id=N, peer_ip=N (nbo), peer_port=N, connected_at=ms }, ... }
 */
static int l_telnetd_sessions(lua_State *L) {
    if (!L) return 0;
    lua_newtable(L);
    struct telnetd_sessions_ctx sc = { .L = L, .idx = 1 };
    shell_io_tcp_foreach(telnetd_sessions_visitor, &sc);
    return 1;
}

/**
 * slm.telnetd_kick(id) — force-disconnect one session.
 * Returns true if a matching session was found.
 */
static int l_telnetd_kick(lua_State *L) {
    if (!L) return 0;
    lua_Integer id = luaL_checkinteger(L, 1);
    if (id < 0 || id > 0xFFFFFFFF) {
        return luaL_argerror(L, 1, "id out of range");
    }
    bool kicked = shell_io_tcp_kick((uint32_t)id);
    lua_pushboolean(L, kicked);
    return 1;
}

/* ============================================================================
 * slm.telemetryd_* — TCP telemetry-feed bindings.
 *
 * Same flat-namespace convention as slm.telnetd_*. Mutators
 * (start/stop/kick) live on the admin table; readers (status / sessions)
 * live on the safe table so any operator console can poll counts.
 * Header is pulled in at the top of the file alongside the other
 * shell/TCP headers.
 * ============================================================================ */

static int l_telemetryd_start(lua_State *L) {
    if (!L) return 0;
    int port = luaL_optinteger(L, 1, TCP_TELEMETRY_DEFAULT_PORT);
    if (port < 1 || port > 65535) {
        return luaL_argerror(L, 1, "port must be 1..65535");
    }
    if (!net_is_up() && net_init() != 0) {
        lua_pushinteger(L, -1);
        return 1;
    }
    int rc = tcp_telemetry_server_start((uint16_t)port);
    lua_pushinteger(L, rc);
    return 1;
}

static int l_telemetryd_stop(lua_State *L) {
    if (!L) return 0;
    bool was = tcp_telemetry_server_running();
    if (was) tcp_telemetry_server_stop();
    lua_pushboolean(L, was);
    return 1;
}

static int l_telemetryd_status(lua_State *L) {
    if (!L) return 0;
    struct tcp_telemetry_server_stats st;
    tcp_telemetry_server_get_stats(&st);

    lua_newtable(L);
    lua_pushboolean(L, st.listening);          lua_setfield(L, -2, "running");
    lua_pushinteger(L, st.port);               lua_setfield(L, -2, "port");
    lua_pushinteger(L, st.sessions_active);    lua_setfield(L, -2, "active");
    lua_pushinteger(L, st.sessions_opened);    lua_setfield(L, -2, "opened");
    lua_pushinteger(L, st.sessions_closed);    lua_setfield(L, -2, "closed");
    lua_pushinteger(L, MAX_TELEMETRY_SESSIONS); lua_setfield(L, -2, "max");
    lua_pushinteger(L, (lua_Integer)st.samples_dequeued);
    lua_setfield(L, -2, "samples_dequeued");
    lua_pushinteger(L, (lua_Integer)st.samples_delivered);
    lua_setfield(L, -2, "samples_delivered");
    lua_pushinteger(L, (lua_Integer)st.samples_dropped);
    lua_setfield(L, -2, "samples_dropped");
    lua_pushinteger(L, (lua_Integer)st.accept_rejects);
    lua_setfield(L, -2, "accept_rejects");
    return 1;
}

struct telemetryd_sessions_ctx {
    lua_State *L;
    int        idx;
};

static bool telemetryd_sessions_visitor(
    const struct tcp_telemetry_session_info *info, void *c) {
    struct telemetryd_sessions_ctx *sc = c;
    lua_State *L = sc->L;

    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)info->session_id);
    lua_setfield(L, -2, "id");
    lua_pushinteger(L, (lua_Integer)info->peer_ip);
    lua_setfield(L, -2, "peer_ip");
    lua_pushinteger(L, (lua_Integer)info->peer_port);
    lua_setfield(L, -2, "peer_port");
    lua_pushinteger(L, (lua_Integer)info->connected_at_ms);
    lua_setfield(L, -2, "connected_at");
    lua_pushinteger(L, (lua_Integer)info->samples_sent);
    lua_setfield(L, -2, "samples_sent");
    lua_pushinteger(L, (lua_Integer)info->bytes_sent);
    lua_setfield(L, -2, "bytes_sent");
    lua_pushinteger(L, (lua_Integer)info->drops);
    lua_setfield(L, -2, "drops");
    lua_pushstring(L, info->filter);
    lua_setfield(L, -2, "filter");

    lua_rawseti(L, -2, sc->idx++);
    return true;
}

static int l_telemetryd_sessions(lua_State *L) {
    if (!L) return 0;
    lua_newtable(L);
    struct telemetryd_sessions_ctx sc = { .L = L, .idx = 1 };
    tcp_telemetry_server_foreach(telemetryd_sessions_visitor, &sc);
    return 1;
}

static int l_telemetryd_kick(lua_State *L) {
    if (!L) return 0;
    lua_Integer id = luaL_checkinteger(L, 1);
    if (id < 0 || id > 0xFFFFFFFF) {
        return luaL_argerror(L, 1, "id out of range");
    }
    lua_pushboolean(L, tcp_telemetry_server_kick((uint32_t)id));
    return 1;
}

/**
 * slm.http_get(url, dest) — fetch one HTTP resource into the VFS.
 * Requires networking to already be initialized and usable.
 * Returns a result table on success, nil and a message on any error.
 */
static int l_http_get(lua_State *L) {
    if (!L) return 0;
    const char *url = luaL_checkstring(L, 1);
    const char *path = luaL_checkstring(L, 2);
    const char *expected_sha256 = luaL_optstring(L, 3, NULL);
    struct net_http_get_result result;
    struct net_info info;
    char resolved[VFS_MAX_PATH];

    if (shell_resolve_path(path, resolved, sizeof(resolved)) < 0) {
        lua_pushnil(L);
        lua_pushliteral(L, "destination path too long");
        return 2;
    }
    if (!net_is_up() || net_get_info(&info) != 0 || !info.link_up ||
        (info.dhcp_enabled && info.dhcp_status == NET_DHCP_PENDING)) {
        lua_pushnil(L);
        lua_pushliteral(L, "network not ready");
        return 2;
    }
    const int rc = net_http_get_file(url, resolved, expected_sha256, &result);
    if (rc != 0) {
        const char *reason = net_http_failure_reason(&result);
        lua_pushnil(L);
        if (reason) {
            lua_pushstring(L, reason);
        } else {
            lua_pushfstring(L, "fetch failed (rc=%d status=%d result=%d lwip=%d)", rc,
                            (int)result.http_status, result.httpc_result, result.lwip_err);
        }
        return 2;
    }

    lua_createtable(L, 0, 8);
    lua_pushinteger(L, (lua_Integer)result.http_status);
    lua_setfield(L, -2, "status");
    lua_pushinteger(L, (lua_Integer)result.bytes_received);
    lua_setfield(L, -2, "bytes_received");
    lua_pushinteger(L, (lua_Integer)result.content_length);
    lua_setfield(L, -2, "content_length");
    lua_pushinteger(L, (lua_Integer)result.httpc_result);
    lua_setfield(L, -2, "httpc_result");
    lua_pushinteger(L, (lua_Integer)result.lwip_err);
    lua_setfield(L, -2, "lwip_err");
    lua_pushboolean(L, result.hash_checked != 0);
    lua_setfield(L, -2, "hash_checked");
    lua_pushboolean(L, result.hash_verified != 0);
    lua_setfield(L, -2, "hash_verified");
    lua_pushstring(L, result.sha256_hex);
    lua_setfield(L, -2, "sha256");
    lua_pushstring(L, resolved);
    lua_setfield(L, -2, "dest");
    return 1;
}
#endif /* ENABLE_NETWORKING */

/* =============================================================================
 * Hailo-8/8L NPU bindings (slm.hailo.*)
 *
 * Scripts drive the Hailo backend through the same inference_device
 * abstraction the scheduler policy uses. The nested `slm.hailo` table
 * exposes three functions:
 *
 *   slm.hailo.load(path)              Load an HEF from VFS, return handle int
 *                                     (>=0) on success, nil on failure. No
 *                                     name derivation — the handle is the
 *                                     only thing callers need.
 *   slm.hailo.infer(handle, input)    input is a Lua string used as the
 *                                     INT8 input tensor; length must equal
 *                                     the model's input_bytes. Returns the
 *                                     INT8 output as a Lua string, or nil
 *                                     on any error. No partial outputs.
 *   slm.hailo.status()                Returns a table:
 *                                       {available=bool, name=str|nil,
 *                                        slots_in_use=int, slots_max=int}
 *                                     `available` is true iff the
 *                                     "hailo-8" inference_device is
 *                                     registered AND its backend_init
 *                                     succeeded (i.e., PCIe probed +
 *                                     firmware booted on a real Pi 5;
 *                                     false on QEMU/x86).
 *
 * All paths size-check against inference_device_find("hailo-8"). When
 * the device is absent (no HAT+ / QEMU / wrong platform) every call
 * returns nil / a status table with available=false — no crashes,
 * no fallbacks. Fallback to CPU belongs in the caller script, not
 * here.
 * ========================================================================== */

/* Hailo NPU bindings are gated on platforms that compile the backend.
 * CMakeLists.txt skips inference_device_hailo.c on x86-64 (no NPU
 * available there), so referencing hailo_backend_* helpers from this
 * file would break the x86 link. The matching `#endif` closes the
 * block right after slm_hailo_lib. */
#if !defined(PLATFORM_X86_64)

/* Backend-specific helpers exposed by inference_device_hailo.h
 * (consolidated PR #355 review). */
#include "inference_device_hailo.h"

/* Hard upper bound on HEF file size the load path will accept. HEFs
 * for Hailo-8/8L top out at a few MB (MobileNetV1 ≈ 4 MB, larger
 * classifiers ≈ 16 MB); 64 MB is well above any realistic HEF and
 * well below the uint32 + size_t arithmetic danger zone. Guards
 * against (info.size + 4095) wrapping in uint32 — info.size is
 * uint32_t per struct vfs_entry_info. */
#define LUA_HAILO_HEF_MAX_BYTES (64u * 1024u * 1024u)

/* Hard upper bound on a single tensor (input or output). HEFs declare
 * per-pad shapes, the parser multiplies them into cfg.input_bytes /
 * cfg.output_bytes, and slm.hailo.infer sizes its output buffer from
 * that. 16 MB covers every realistic classifier / detector we care
 * about (MobileNetV1 input = 150 KB, segmentation outputs ≈ 4 MB)
 * without letting a malformed HEF produce a uint32_t wrap in
 * (expected_out + 4095) or a giant pmm_alloc_pages request. */
#define LUA_HAILO_TENSOR_MAX_BYTES (16u * 1024u * 1024u)

/* Hailo-8L inference tensors are INT8; matches the dtype hailo_backend_run
 * asserts before submission. */
#ifndef INF_DTYPE_INT8
#define INF_DTYPE_INT8 3
#endif

static struct inference_device *lua_hailo_dev(void)
{
    return inference_device_find("hailo-8");
}

/* slm.hailo.load(path) — see the block comment above for contract. */
static int l_hailo_load(lua_State *L)
{
    if (!L) return 0;
    const char *path = luaL_checkstring(L, 1);

    struct inference_device *dev = lua_hailo_dev();
    if (!dev) { lua_pushnil(L); return 1; }

    char resolved[VFS_MAX_PATH];
    if (shell_resolve_path(path, resolved, sizeof(resolved)) < 0) {
        lua_pushnil(L); return 1;
    }

    struct vfs_entry_info info;
    if (vfs_stat_path(resolved, &info) != 0
     || info.type != 0 || info.size == 0
     || info.size > LUA_HAILO_HEF_MAX_BYTES) {
        lua_pushnil(L); return 1;
    }

    /* PMM page-aligned allocation matching slm.model_load's pattern.
     * HEF files on the VFS are a few KB to several MB; this is a
     * transient staging buffer that the backend copies into its own
     * slot-owned tensors, so we free it immediately after load.
     * info.size is already bounded by LUA_HAILO_HEF_MAX_BYTES above
     * so (info.size + 4095) cannot wrap in uint32_t. */
    size_t pages_needed = ((size_t)info.size + 4095) / 4096;
    uint8_t *buf = (uint8_t *)pmm_alloc_pages(pages_needed);
    if (!buf) { lua_pushnil(L); return 1; }

    int bytes_read = vfs_read_path(resolved, (char *)buf, info.size, 0);
    if (bytes_read <= 0) {
        pmm_free_pages(buf, pages_needed);
        lua_pushnil(L); return 1;
    }

    int32_t handle = -1;
    int rc = inference_load_model(dev, buf, (size_t)bytes_read, &handle);
    pmm_free_pages(buf, pages_needed);

    if (rc != 0 || handle < 0) { lua_pushnil(L); return 1; }
    lua_pushinteger(L, handle);
    return 1;
}

/* lua_pcall body: an output tensor's bytes as a string. */
static int lua_hailo_push_output(lua_State *L)
{
    const inference_tensor_t *out = lua_touserdata(L, 1);
    lua_pushlstring(L, out->data, out->n_elems);
    return 1;
}

/* slm.hailo.infer(handle, input_string) — see the block comment above. */
static int l_hailo_infer(lua_State *L)
{
    if (!L) return 0;
    lua_Integer handle = luaL_checkinteger(L, 1);
    size_t in_len = 0;
    const char *in_bytes = luaL_checklstring(L, 2, &in_len);

    struct inference_device *dev = lua_hailo_dev();
    if (!dev || handle < 0 || handle > INT32_MAX) {
        lua_pushnil(L); return 1;
    }

    uint32_t expected_in = 0, expected_out = 0;
    if (hailo_backend_model_sizes((int32_t)handle,
                                  &expected_in, &expected_out) != 0) {
        lua_pushnil(L); return 1;
    }
    if (in_len != (size_t)expected_in) { lua_pushnil(L); return 1; }
    if (expected_in  == 0
     || expected_out == 0
     || expected_in  > LUA_HAILO_TENSOR_MAX_BYTES
     || expected_out > LUA_HAILO_TENSOR_MAX_BYTES) {
        lua_pushnil(L); return 1;
    }

    /* Output tensor buffer. Sized to the model's declared output_bytes;
     * PMM-allocated so we never strain the 16 KB task stack. Freed
     * before return regardless of outcome. expected_out is bounded by
     * LUA_HAILO_TENSOR_MAX_BYTES above, so (expected_out + 4095)
     * cannot wrap in uint32_t. */
    size_t out_pages = ((size_t)expected_out + 4095) / 4096;
    uint8_t *out_buf = (uint8_t *)pmm_alloc_pages(out_pages);
    if (!out_buf) { lua_pushnil(L); return 1; }

    /* shape[0] = 0 when the tensor exceeds uint16 elements. The Hailo
     * backend's run path consults n_elems for rank-1 INT8 tensors,
     * not shape[] — and a 150 KB MobileNet input (224*224*3 = 150528)
     * doesn't fit a uint16_t. Use 0 as an explicit sentinel meaning
     * "consult n_elems" rather than silently saturating at 0xFFFF
     * (which would be a plausible-but-wrong shape). */
    inference_tensor_t in_t = {
        .data    = (void *)in_bytes,   /* inference_run does not mutate in */
        .n_elems = (uint32_t)in_len,
        .dtype   = INF_DTYPE_INT8,
        .rank    = 1,
        .shape   = { (uint16_t)(in_len > 0xFFFFu ? 0u : in_len), 0, 0, 0 },
    };
    inference_tensor_t out_t = {
        .data    = out_buf,
        .n_elems = expected_out,
        .dtype   = INF_DTYPE_INT8,
        .rank    = 1,
        .shape   = { (uint16_t)(expected_out > 0xFFFFu ? 0u : expected_out), 0, 0, 0 },
    };

    int rc = inference_run(dev, (int32_t)handle, &in_t, &out_t);
    if (rc != 0) {
        pmm_free_pages(out_buf, out_pages);
        lua_pushnil(L); return 1;
    }

    /* Protected: the copy can be larger than what is free in the Lua heap,
     * and the pages have to be freed then too. */
    lua_pushcfunction(L, lua_hailo_push_output);
    lua_pushlightuserdata(L, &out_t);
    rc = lua_pcall(L, 1, 1, 0);
    pmm_free_pages(out_buf, out_pages);
    if (rc != LUA_OK) {
        return lua_error(L);
    }
    return 1;
}

/* slm.hailo.status() — see the block comment above. */
static int l_hailo_status(lua_State *L)
{
    if (!L) return 0;
    struct inference_device *dev = lua_hailo_dev();

    lua_newtable(L);
    lua_pushboolean(L, dev != NULL);
    lua_setfield(L, -2, "available");

    if (dev) {
        lua_pushstring(L, "hailo-8");
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, (lua_Integer)hailo_backend_in_use_slots());
        lua_setfield(L, -2, "slots_in_use");
        lua_pushinteger(L, (lua_Integer)hailo_backend_slots_max());
        lua_setfield(L, -2, "slots_max");
    }
    return 1;
}

/*
 * slm.hailo.unload(handle) -> bool
 *
 * Releases the NPU slot claimed by a prior slm.hailo.load(). The four-
 * slot cap means long-running scripts that cycle through models must
 * unload before loading the next one. Returns true on success, false
 * on any failure (device absent, out-of-range handle, already-free
 * slot, underlying free_model error). load()/infer()/unload() form the
 * minimum lifecycle surface a Lua app needs.
 */
static int l_hailo_unload(lua_State *L)
{
    if (!L) return 0;
    lua_Integer handle = luaL_checkinteger(L, 1);

    struct inference_device *dev = lua_hailo_dev();
    if (!dev || handle < 0 || handle > INT32_MAX) {
        lua_pushboolean(L, 0);
        return 1;
    }

    int rc = inference_free_model(dev, (int32_t)handle);
    lua_pushboolean(L, rc == 0);
    return 1;
}

static const luaL_Reg slm_hailo_lib[] = {
    {"load",   l_hailo_load},
    {"infer",  l_hailo_infer},
    {"unload", l_hailo_unload},
    {"status", l_hailo_status},
    {NULL, NULL}
};

#endif /* !PLATFORM_X86_64 — Hailo bindings */

/* =============================================================================
 * Camera bindings (slm.camera.*)
 *
 * Surfaces the camera capture API from kernel/include/camera.h. Two
 * backends sit behind it: "mock" (a .rodata frame embedded by CMake when
 * MOCK_CAMERA_FRAME=ON) and, on Jetson, "imx219-0", the IMX219 on
 * connector J17 (#1235); its capture works after a UEFI-direct boot. Elsewhere
 * "imx219-0" returns -2 (backend not built). See
 * docs/jetson-camera-imx219-plan.md.
 *
 *   slm.camera.open(name)            Returns a handle table {name, capture,
 *                                    close}, or (nil, rc) on failure with
 *                                    rc the camera_open code: -1 unknown
 *                                    name, -2 backend not built, -3 capture
 *                                    failed, slm.camera.ERR_NOT_POWERED
 *                                    (-4) cam_i2c controller not powered
 *                                    (refused before any sensor I2C or
 *                                    RCE access, #1235). Method-style:
 *                                        local cam = slm.camera.open("mock")
 *                                        local f, w, h, b = cam:capture()
 *                                        cam:close()
 *
 *   slm.camera.capture(arg)          Procedural form. arg is either the camera
 *                                    name (string) or a handle table whose
 *                                    .name field is read. Returns
 *                                    (frame_id, width, height, bayer) on
 *                                    success, (nil, rc) on failure with the
 *                                    same rc values as open (-1 also for a
 *                                    bad argument). frame_id is a
 *                                    small integer that names the kernel-side
 *                                    buffer for preprocess_mnist (only 0 is
 *                                    valid today — the mock's .rodata frame).
 *
 *   slm.camera.close(arg)            Procedural form. Returns true. The mock
 *                                    backend owns no per-call resources;
 *                                    real backends will release DMA buffers
 *                                    here.
 *
 *   slm.camera.preprocess_mnist(frame_id, width, height, bayer)
 *                                    Decode the frame named by frame_id into
 *                                    3,136 bytes of fp32 in [0, 1] suitable
 *                                    for slm.model_infer_bytes. Returns the
 *                                    bytes string on success; (nil, rc<0) on
 *                                    error. rc values:
 *                                      -1 = bad frame_id (only 0 today)
 *                                      -2 = mock backend not embedded
 *                                      -3 = (w, h, bayer) don't match the
 *                                           backing frame's geometry
 *                                      <0 from camera_preprocess_mnist for
 *                                          unsupported geometry
 *
 * Frame bytes are not exposed to Lua because the 1640x1232 RAW10 frame is
 * 2.5 MB — well above the 1 MB Lua heap. preprocess_mnist therefore reads
 * the bytes through the kernel-side frame_id; future small-mode captures
 * (e.g. 640x480) could grow a string-bytes overload.
 * ========================================================================== */

/* Bound on every recognised backend name. Real names ("mock",
 * "imx219-0", future "imx219-1") are short; cap at 31 chars + NUL. */
#define LUA_CAMERA_NAME_MAX 32u

/* Resolve the first argument of a camera method to a backend name and
 * copy it into out_buf. Accepts a Lua string at idx OR a handle table
 * whose .name field is a string (so cam:capture() works through Lua's
 * a:b() == a.b(a) sugar). Copying — rather than returning a pointer
 * into the Lua VM's string heap — keeps the result valid past any
 * subsequent Lua API call without depending on the caller to leave the
 * source string anchored on the stack. Returns 0 on success, -1 on
 * any failure (wrong type, missing .name, name longer than the cap).
 * out_buf is left zero-initialised on failure. */
static int l_camera_arg_name(lua_State *L, int idx,
                             char *out_buf, size_t out_n) {
    if (!out_buf || out_n == 0u) return -1;
    out_buf[0] = '\0';

    const char *src = NULL;
    size_t src_len  = 0;
    int from_table  = 0;

    if (lua_type(L, idx) == LUA_TSTRING) {
        src = lua_tolstring(L, idx, &src_len);
    } else if (lua_type(L, idx) == LUA_TTABLE) {
        lua_getfield(L, idx, "name");
        if (lua_type(L, -1) == LUA_TSTRING) {
            src = lua_tolstring(L, -1, &src_len);
            from_table = 1;
        } else {
            lua_pop(L, 1);
            return -1;
        }
    } else {
        return -1;
    }

    int rc = 0;
    if (!src || src_len + 1u > out_n) {
        rc = -1;
    } else {
        __builtin_memcpy(out_buf, src, src_len);
        out_buf[src_len] = '\0';
    }
    if (from_table) lua_pop(L, 1);
    return rc;
}

static int l_camera_capture(lua_State *L);
static int l_camera_close(lua_State *L);

static int l_camera_open(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_checkstring(L, 1);
    struct camera_frame frame;
    int rc = camera_open(name, &frame);
    if (rc != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, (lua_Integer)rc);
        return 2;
    }
    /* Build the handle table: {name=name, capture=fn, close=fn}.
     * Plain table — no metatable needed. cam:capture() works because
     * Lua passes the table as self into the function stored at .capture. */
    lua_newtable(L);
    lua_pushstring(L, name);
    lua_setfield(L, -2, "name");
    lua_pushcfunction(L, l_camera_capture);
    lua_setfield(L, -2, "capture");
    lua_pushcfunction(L, l_camera_close);
    lua_setfield(L, -2, "close");
    return 1;
}

static int l_camera_capture(lua_State *L) {
    if (!L) return 0;
    char name[LUA_CAMERA_NAME_MAX];
    if (l_camera_arg_name(L, 1, name, sizeof(name)) != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, -1);
        return 2;
    }
    struct camera_frame frame;
    int rc = camera_open(name, &frame);
    if (rc != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, (lua_Integer)rc);
        return 2;
    }
    lua_pushinteger(L, 0);                              /* frame_id */
    lua_pushinteger(L, (lua_Integer)frame.width);
    lua_pushinteger(L, (lua_Integer)frame.height);
    lua_pushinteger(L, (lua_Integer)frame.bayer);
    return 4;
}

static int l_camera_close(lua_State *L) {
    if (!L) return 0;
    /* Mock backend has no per-handle state to release. Argument is
     * accepted (string or handle table) but unused — call the resolver
     * for its side effect of validating the input shape. */
    char name[LUA_CAMERA_NAME_MAX];
    (void)l_camera_arg_name(L, 1, name, sizeof(name));
    lua_pushboolean(L, 1);
    return 1;
}

static int l_camera_preprocess_mnist(lua_State *L) {
    if (!L) return 0;
    lua_Integer frame_id = luaL_checkinteger(L, 1);
    lua_Integer width    = luaL_checkinteger(L, 2);
    lua_Integer height   = luaL_checkinteger(L, 3);
    lua_Integer bayer    = luaL_checkinteger(L, 4);
    /* Optional camera-name (5th arg). Defaults to "mock" so existing
     * Lua callers continue to work unchanged; pass "imx219-0" on
     * Jetson to feed a real captured frame through the same
     * MNIST preprocess pipeline. The whole `preprocess_mnist` shape
     * is MNIST-specific (1640×1232 RGGB → green-only → 28×28 fp32)
     * and will be replaced by composable Rust-side preprocessing
     * — see follow-up issue. */
    const char *name = luaL_optstring(L, 5, "mock");

    /* Optional `invert` (6th arg) — flips output polarity so raw
     * photographic data (black ink on white paper) matches MNIST's
     * trained convention (bright stroke on dark background). When
     * omitted, the per-backend recommendation from
     * `camera_frame.recommended_invert` is used (mock: false, imx219:
     * true). Pass an explicit boolean to override.
     *
     * Optional `center_crop` (7th arg) — sample the central 616×616
     * of the sensor instead of the full 1232×1232. Required for the
     * IMX219 backend whose wide-angle lens has heavy vignette in the
     * corners (the Tegra ISP that would normally apply lens-shading
     * correction isn't reachable from SLM-OS). When omitted, the
     * per-backend recommendation from
     * `camera_frame.recommended_center_crop` is used.
     *
     * The defaults can only be resolved after camera_open populates
     * the frame, so the explicit-pass cases are captured here and
     * defaulted below. */
    bool invert_explicit      = !lua_isnoneornil(L, 6);
    bool center_crop_explicit = !lua_isnoneornil(L, 7);
    int  invert_arg            = invert_explicit      ? lua_toboolean(L, 6) : 0;
    int  center_crop_arg       = center_crop_explicit ? lua_toboolean(L, 7) : 0;

    /* Optional `normalize_mode` (8th arg) — see CAMERA_NORMALIZE_*
     * in camera.h. Default NONE. Modes 1..3 require a stored flat-
     * field reference (capture one via slm.camera.flatfield_capture)
     * and only work when center_crop=true. */
    lua_Integer normalize_mode = luaL_optinteger(L, 8,
                                                 (lua_Integer)CAMERA_NORMALIZE_NONE);
    if (normalize_mode < 0 || normalize_mode >= (lua_Integer)CAMERA_NORMALIZE_COUNT) {
        return luaL_error(L, "normalize_mode out of range [0, %d)",
                          (int)CAMERA_NORMALIZE_COUNT);
    }

    if (frame_id != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, -1);
        return 2;
    }
    struct camera_frame frame;
    if (camera_open(name, &frame) != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, -2);
        return 2;
    }
    if ((uint32_t)width  != frame.width
     || (uint32_t)height != frame.height
     || (uint32_t)bayer  != frame.bayer) {
        lua_pushnil(L);
        lua_pushinteger(L, -3);
        return 2;
    }
    bool invert      = invert_explicit      ? (bool)invert_arg
                                            : frame.recommended_invert;
    bool center_crop = center_crop_explicit ? (bool)center_crop_arg
                                            : frame.recommended_center_crop;

    /* 3,136 bytes on the kernel-task stack — STACK_SIZE is 64 KB
     * (kernel/include/config.h), so this is ~5% of budget. Stack
     * intentional: a PMM page would have to live across
     * lua_pushlstring, whose OOM path longjmps via LUAI_THROW
     * (kernel/lib/lua/src/ldo.c) and would skip pmm_free_pages,
     * leaking the page. Stack-resident output unwinds for free. */
    uint8_t out[CAMERA_MNIST_OUT_BYTES];
    int rc = camera_preprocess_mnist(frame.data, frame.size,
                                     frame.width, frame.height,
                                     frame.bayer, frame.format,
                                     invert, center_crop,
                                     (uint32_t)normalize_mode,
                                     out, sizeof(out));
    if (rc != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, rc);
        return 2;
    }
    lua_pushlstring(L, (const char *)out, sizeof(out));
    return 1;
}

/* =============================================================================
 * Flat-field calibration bindings
 *
 *   slm.camera.flatfield_capture(name)
 *       Capture one frame from `name` (default "imx219-0"; pass "mock"
 *       to seed a degenerate uniform reference for testing) and store
 *       its per-block green-channel sums as the flat-field reference.
 *       Returns 0 on success or a negative rc: a camera_open code
 *       (including slm.camera.ERR_NOT_POWERED) when the capture fails,
 *       else a camera_flatfield_capture code.
 *
 *   slm.camera.flatfield_clear()
 *       Drop the stored reference. Subsequent FLATFIELD_* preprocess
 *       calls return -3 until another capture lands.
 *
 *   slm.camera.flatfield_valid()
 *       Boolean: true if a reference is currently stored.
 *
 *   slm.camera.flatfield_get(i, j)
 *       Read one cell of the stored reference. Returns the green-
 *       channel sum (integer 0..61710 for the centre-crop geometry)
 *       or nil if (i, j) out of range or no reference stored.
 *
 *   slm.camera.flatfield_anchor(mode)
 *       Read the per-mode anchor scalar. Useful for plotting how
 *       different anchor choices change the corrected output's
 *       reference brightness. Returns nil if no reference stored.
 *
 *   slm.camera.NORMALIZE_NONE / FLATFIELD_CENTER / FLATFIELD_MAX /
 *   FLATFIELD_MID_EDGE
 *       Constants matching the CAMERA_NORMALIZE_* enum, exposed on
 *       the namespace so Lua callers don't hard-code numbers.
 * ========================================================================== */

static int l_camera_flatfield_capture(lua_State *L) {
    if (!L) return 0;
    const char *name = luaL_optstring(L, 1, "imx219-0");
    struct camera_frame frame;
    int rc = camera_open(name, &frame);
    if (rc != 0) {
        lua_pushinteger(L, rc);
        return 1;
    }
    rc = camera_flatfield_capture(frame.data, frame.size,
                                  frame.width, frame.height,
                                  frame.bayer, frame.format);
    lua_pushinteger(L, rc);
    return 1;
}

static int l_camera_flatfield_clear(lua_State *L) {
    if (!L) return 0;
    camera_flatfield_clear();
    return 0;
}

static int l_camera_flatfield_valid(lua_State *L) {
    if (!L) return 0;
    lua_pushboolean(L, camera_flatfield_is_valid() ? 1 : 0);
    return 1;
}

static int l_camera_flatfield_get(lua_State *L) {
    if (!L) return 0;
    lua_Integer i = luaL_checkinteger(L, 1);
    lua_Integer j = luaL_checkinteger(L, 2);
    if (i < 0 || j < 0
     || i >= (lua_Integer)CAMERA_FLATFIELD_DIM
     || j >= (lua_Integer)CAMERA_FLATFIELD_DIM) {
        lua_pushnil(L);
        return 1;
    }
    uint32_t v = camera_flatfield_get((uint32_t)i, (uint32_t)j);
    if (v == UINT32_MAX) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, (lua_Integer)v);
    }
    return 1;
}

static int l_camera_flatfield_anchor(lua_State *L) {
    if (!L) return 0;
    lua_Integer mode = luaL_checkinteger(L, 1);
    uint32_t v = camera_flatfield_anchor((uint32_t)mode);
    if (v == UINT32_MAX) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, (lua_Integer)v);
    }
    return 1;
}

/* =============================================================================
 * Frame metrics bindings (#1235, scripts/camera_metrics.lua)
 *
 *   slm.camera.bayer_stats([name])
 *       Per-Bayer-channel statistics of the frame `name` (default
 *       "imx219-0") produced last, without capturing again (see
 *       camera_last_frame). Returns a table keyed "R", "Gr", "Gb", "B",
 *       each {count, mean_milli, var_milli, min, max, hist = {16 bins},
 *       zeros, zero_rows, zero_row_min/max, zero_col_min/max}
 *       over the 10-bit sample (mean/variance in thousandths, since
 *       the kernel Lua is LUA_32BITS), or (nil, rc) on failure. The
 *       scan runs in C in this task with no lock held, prints nothing.
 *
 *   slm.camera.imx219_capture_status()
 *       The capture_status of the last CAPTURE_REQUEST, successful or
 *       not: {status, err_data, notify_bits, frame_id, sof_ts, eof_ts,
 *       sof_eof_ns, sof_us31, flags, src_stream, vc}. err_data,
 *       notify_bits, sof_ts and eof_ts (ns) are "0x..." strings;
 *       sof_eof_ns is EOF-SOF in ns and sof_us31 is SOF in µs modulo
 *       2^31. nil if the last capture got no STATUS_IND (always nil
 *       off Jetson).
 * ========================================================================== */

static int l_camera_bayer_stats(lua_State *L) {
    if (!L) {
        return 0;
    }
    const char *name = luaL_optstring(L, 1, "imx219-0");
    struct camera_frame frame;
    int rc = camera_last_frame(name, &frame);
    if (rc != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, rc);
        return 2;
    }
    /* ~400 B on the task stack; filled before any Lua allocation so
     * a longjmp from lua_createtable leaks nothing. */
    struct camera_bayer_stats st;
    rc = camera_bayer_stats(frame.data, frame.size, frame.width,
                            frame.height, frame.bayer, frame.format, &st);
    if (rc != 0) {
        lua_pushnil(L);
        lua_pushinteger(L, rc);
        return 2;
    }
    static const char *const ch_names[CAMERA_BAYER_CH_COUNT] = {
        "R", "Gr", "Gb", "B",
    };
    lua_createtable(L, 0, (int)CAMERA_BAYER_CH_COUNT);
    for (uint32_t ch = 0; ch < CAMERA_BAYER_CH_COUNT; ch++) {
        /* Raw sums are 64-bit and the kernel Lua has 32-bit integers
         * and floats (LUA_32BITS): hand over fixed-point results. */
        uint32_t mean_milli = 0u, var_milli = 0u;
        (void)camera_bayer_mean_var_milli(&st, ch, &mean_milli, &var_milli);
        lua_createtable(L, 0, 6);
        lua_pushinteger(L, (lua_Integer)st.count[ch]);
        lua_setfield(L, -2, "count");
        lua_pushinteger(L, (lua_Integer)mean_milli);
        lua_setfield(L, -2, "mean_milli");
        lua_pushinteger(L, (lua_Integer)var_milli);
        lua_setfield(L, -2, "var_milli");
        lua_pushinteger(L, (lua_Integer)st.min[ch]);
        lua_setfield(L, -2, "min");
        lua_pushinteger(L, (lua_Integer)st.max[ch]);
        lua_setfield(L, -2, "max");
        /* Zero-sample placement (#1235): -1 ranges when there are none. */
        bool has_zero = st.zero_count[ch] != 0u;
        lua_pushinteger(L, (lua_Integer)st.zero_count[ch]);
        lua_setfield(L, -2, "zeros");
        lua_pushinteger(L, (lua_Integer)st.zero_rows[ch]);
        lua_setfield(L, -2, "zero_rows");
        lua_pushinteger(L, has_zero ? (lua_Integer)st.zero_row_min[ch] : -1);
        lua_setfield(L, -2, "zero_row_min");
        lua_pushinteger(L, has_zero ? (lua_Integer)st.zero_row_max[ch] : -1);
        lua_setfield(L, -2, "zero_row_max");
        lua_pushinteger(L, has_zero ? (lua_Integer)st.zero_col_min[ch] : -1);
        lua_setfield(L, -2, "zero_col_min");
        lua_pushinteger(L, has_zero ? (lua_Integer)st.zero_col_max[ch] : -1);
        lua_setfield(L, -2, "zero_col_max");
        lua_createtable(L, (int)CAMERA_STATS_HIST_BINS, 0);
        for (uint32_t b = 0; b < CAMERA_STATS_HIST_BINS; b++) {
            lua_pushinteger(L, (lua_Integer)st.hist[ch][b]);
            lua_rawseti(L, -2, (lua_Integer)b + 1);
        }
        lua_setfield(L, -2, "hist");
        lua_setfield(L, -2, ch_names[ch]);
    }
    return 1;
}

/* Push "0x<hex>" for a 64-bit value (no leading zeros). */
static void l_push_hex64(lua_State *L, uint64_t v) {
    char buf[19];
    char *p = &buf[sizeof(buf) - 1];
    *p = '\0';
    do {
        *--p = "0123456789abcdef"[v & 0xFu];
        v >>= 4;
    } while (v != 0u);
    *--p = 'x';
    *--p = '0';
    lua_pushstring(L, p);
}

static int l_camera_imx219_capture_status(lua_State *L) {
    if (!L) {
        return 0;
    }
    struct camrtc_capture_status cs;
    if (imx219_last_capture_status(&cs) != 0) {
        lua_pushnil(L);
        return 1;
    }
    /* The kernel Lua has 32-bit integers (LUA_32BITS): 64-bit and
     * full-range 32-bit fields (err_data, flags) go over as hex strings,
     * and the timestamps also as 32-bit-safe derived values. frame_id
     * is 16-bit and status a small code, so both stay integers. */
    lua_createtable(L, 0, 11);
    lua_pushinteger(L, (lua_Integer)cs.status);
    lua_setfield(L, -2, "status");
    l_push_hex64(L, cs.err_data);
    lua_setfield(L, -2, "err_data");
    l_push_hex64(L, cs.notify_bits);
    lua_setfield(L, -2, "notify_bits");
    lua_pushinteger(L, (lua_Integer)cs.frame_id);
    lua_setfield(L, -2, "frame_id");
    l_push_hex64(L, cs.sof_timestamp);
    lua_setfield(L, -2, "sof_ts");
    l_push_hex64(L, cs.eof_timestamp);
    lua_setfield(L, -2, "eof_ts");
    /* SOF->EOF in ns (one frame readout, ~23 ms) and SOF in µs modulo
     * 2^31 (differences between captures stay right across the wrap
     * for gaps under ~35 min). An EOF before SOF reports -1. */
    uint64_t d = (cs.eof_timestamp >= cs.sof_timestamp)
               ? cs.eof_timestamp - cs.sof_timestamp : UINT64_MAX;
    lua_pushinteger(L, (d > (uint64_t)INT32_MAX) ? -1 : (lua_Integer)d);
    lua_setfield(L, -2, "sof_eof_ns");
    lua_pushinteger(L, (lua_Integer)((cs.sof_timestamp / 1000u)
                                     & (uint64_t)INT32_MAX));
    lua_setfield(L, -2, "sof_us31");
    l_push_hex64(L, cs.flags);
    lua_setfield(L, -2, "flags");
    lua_pushinteger(L, (lua_Integer)cs.src_stream);
    lua_setfield(L, -2, "src_stream");
    lua_pushinteger(L, (lua_Integer)cs.virtual_channel);
    lua_setfield(L, -2, "vc");
    return 1;
}

static const luaL_Reg slm_camera_lib[] = {
    {"bayer_stats",           l_camera_bayer_stats},
    {"imx219_capture_status", l_camera_imx219_capture_status},
    {"open",                l_camera_open},
    {"capture",             l_camera_capture},
    {"close",               l_camera_close},
    {"preprocess_mnist",    l_camera_preprocess_mnist},
    {"flatfield_capture",   l_camera_flatfield_capture},
    {"flatfield_clear",     l_camera_flatfield_clear},
    {"flatfield_valid",     l_camera_flatfield_valid},
    {"flatfield_get",       l_camera_flatfield_get},
    {"flatfield_anchor",    l_camera_flatfield_anchor},
    {NULL, NULL}
};

/* ========================================================================
 * slm.camera.imx219_* — operator tuning surface (admin-only)
 *
 * The IMX219's analog gain, digital gain, and exposure live as
 * file-scope statics in kernel/drivers/camera/imx219.c and are
 * written to the sensor on every mode-init (i.e. every capture).
 * These four bindings let an operator sweep them from Lua to find
 * a usable combo for the current scene without rebuilding.
 *
 *   imx219_set_gain(analog, digital)  - analog ∈ [0, 255],
 *                                       digital ∈ [0, 0xFFFF]
 *                                       (sensor cap 0x0FFF). Returns 0
 *                                       on success.
 *   imx219_get_gain()                 - returns (analog, digital).
 *   imx219_set_exposure(lines)        - lines ∈ [0, 0xFFFF].
 *                                       Returns 0 on success.
 *   imx219_get_exposure()             - returns lines.
 *
 * While the sensor is not streaming the setters only stage the value
 * (return 0, every platform) and it takes effect on the next
 * capture's mode-init. On a streaming sensor they also push it to the
 * sensor over I2C and return that write's rc: an imx219 / tegra_i2c
 * code, not a camera_open code. "cam_i2c not powered" (no MMIO done)
 * is slm.camera.IMX219_ERR_NOT_POWERED (-6) here; the camera_open
 * equivalent returned by open/capture is slm.camera.ERR_NOT_POWERED
 * (-4). The running sensor doesn't latch them mid-frame. See the
 * `imx219_runtime_*` block in imx219.c for the iteration history
 * that motivated the defaults.
 * ======================================================================== */

static int l_camera_imx219_set_gain(lua_State *L) {
    if (!L) return 0;
    lua_Integer analog  = luaL_checkinteger(L, 1);
    lua_Integer digital = luaL_checkinteger(L, 2);
    if (analog < 0 || analog > UINT8_MAX) {
        return luaL_error(L, "analog gain out of range [0, %d]",
                          (int)UINT8_MAX);
    }
    if (digital < 0 || digital > UINT16_MAX) {
        return luaL_error(L, "digital gain out of range [0, %d]",
                          (int)UINT16_MAX);
    }
    int rc = imx219_set_runtime_gain((uint8_t)analog, (uint16_t)digital);
    lua_pushinteger(L, rc);
    return 1;
}

static int l_camera_imx219_get_gain(lua_State *L) {
    if (!L) return 0;
    uint8_t  analog  = 0u;
    uint16_t digital = 0u;
    imx219_get_runtime_gain(&analog, &digital);
    lua_pushinteger(L, (lua_Integer)analog);
    lua_pushinteger(L, (lua_Integer)digital);
    return 2;
}

static int l_camera_imx219_set_exposure(lua_State *L) {
    if (!L) return 0;
    lua_Integer lines = luaL_checkinteger(L, 1);
    if (lines < 0 || lines > UINT16_MAX) {
        return luaL_error(L, "exposure lines out of range [0, %d]",
                          (int)UINT16_MAX);
    }
    int rc = imx219_set_runtime_exposure((uint16_t)lines);
    lua_pushinteger(L, rc);
    return 1;
}

static int l_camera_imx219_get_exposure(lua_State *L) {
    if (!L) return 0;
    uint16_t lines = imx219_get_runtime_exposure();
    lua_pushinteger(L, (lua_Integer)lines);
    return 1;
}

/* Lua wrapper around imx219_session_close (see imx219.h for the
 * channel-leak caveat). Returns true if the session was open and
 * is now closed, false if it was already closed. Either way the
 * replies the camera firmware still owes are forgotten (#1874), that to
 * a capture only once the firmware confirms that its channel is halted;
 * the console says so if it doesn't, and calling this again retries. */
static int l_camera_imx219_session_reset(lua_State *L) {
    if (!L) return 0;
    bool was_open = imx219_session_is_open();
    imx219_session_close();
    /* Also the explicit reset for a wedged or faulted cam_i2c
     * controller: clears the wedged flag and marks the bus unpowered, so
     * the next capture brings the controller up again. */
    (void)imx219_cam_bus_reset();
    lua_pushboolean(L, was_open ? 1 : 0);
    return 1;
}

/* Admin-only camera bindings appended onto the slm.camera namespace
 * when the Lua state is opened in admin mode. */
static const luaL_Reg slm_camera_lib_admin[] = {
    {"imx219_set_gain",       l_camera_imx219_set_gain},
    {"imx219_get_gain",       l_camera_imx219_get_gain},
    {"imx219_set_exposure",   l_camera_imx219_set_exposure},
    {"imx219_get_exposure",   l_camera_imx219_get_exposure},
    {"imx219_session_reset",  l_camera_imx219_session_reset},
    {NULL, NULL}
};

/* SLM library functions */
static const luaL_Reg slm_lib_safe[] = {
    {"print", l_print},
    {"uptime", l_uptime},
    {"uptime_us", l_uptime_us},
    {"mem_stats", l_mem_stats},
    {"tasks", l_tasks},
    {"sleep", l_sleep},
    {"yield", l_yield},
    {"version", l_version},
    {"cpu_count", l_cpu_count},
    {"cpu_id", l_cpu_id},
    /* Component management */
    {"component_count", l_component_count},
    {"component_list", l_component_list},
    {"component_find", l_component_find},
    /* Model memory and inference */
    {"model_stats", l_model_stats},
    {"model_find", l_model_find},
    /* Message routing */
    {"msg_publish", l_msg_publish},
    {"msg_publish_priority", l_msg_publish_priority},
    {"msg_subscribe", l_msg_subscribe},
    {"msg_unsubscribe", l_msg_unsubscribe},
    {"msg_drain", l_msg_drain},
    /* Scheduler */
    {"sched_policy", l_sched_policy},
    {"sched_stats", l_sched_stats},
    {"sched_policy_list", l_sched_policy_list},
    {"ai_sched_stats", l_ai_sched_stats},
    {"ai_sched_decision", l_ai_sched_decision},
#if defined(CONFIG_AI_SCHEDULER)
    /* AI decision-trace ring (#880, sub-ticket of #61). Mutators in
     * admin lib below; this entry exposes the read-only stats getter. */
    {"sched_aitrace_stats", l_sched_aitrace_stats},
#endif
    /* Admin & telemetry suite (M1) */
    {"sched_decision_rate", l_sched_decision_rate},
    {"latency_histogram", l_latency_histogram},
    /* Admin & telemetry suite (M2) — read-only */
    {"gpu_use_get", l_gpu_use_get},
    {"gpu_use_status", l_gpu_use_status},
    /* Admin & telemetry suite (M3) — read-only */
    {"eviction_decision_rate", l_eviction_decision_rate},
    {"inference_rate", l_inference_rate},
    /* Admin & telemetry suite (M4) — telemetry feed */
    {"telemetry_publish", l_msg_publish},
    {"telemetry_subscribe", l_msg_subscribe},
    {"telemetry_unsubscribe", l_msg_unsubscribe},
    {"telemetry_stats", l_telemetry_stats},
    /* Admin & telemetry suite (M5) — model engine registry */
    {"model_engines", l_model_engines},
    {"model_meta", l_model_meta},
    /* CPU info */
    {"cpu_info", l_cpu_info},
    {"term_size", l_term_size},
    /* Memory / VMM / IPC */
    {"vmm_stats", l_vmm_stats},
    {"ipc_stats", l_ipc_stats},
    /* Eviction */
    {"eviction_policy", l_eviction_policy},
    {"eviction_stats", l_eviction_stats},
    /* Extended model bindings */
    {"model_list", l_model_list},
    {"model_info", l_model_info},
    {"infer_stats", l_infer_stats},
    /* Dynamic batching — read-only status (#860). */
    {"infer_batch_status", l_infer_batch_status},
    {"gpu_status", l_gpu_status},
    /* Shell integration */
    {"read_line", l_read_line},
    {"try_getc", l_try_getc},
#if defined(ENABLE_NETWORKING)
    /* TCP shell daemon (Phase 3) */
    {"telnetd_status",   l_telnetd_status},
    {"telnetd_sessions", l_telnetd_sessions},
    {"telemetryd_status",   l_telemetryd_status},
    {"telemetryd_sessions", l_telemetryd_sessions},
#endif
    {NULL, NULL}
};

static const luaL_Reg slm_lib_admin[] = {
    /* Component management */
    {"component_run", l_component_run},
    {"component_hot_swap", l_component_hot_swap},
    {"component_hot_swap_stateful", l_component_hot_swap_stateful},
    /* Model memory and inference */
    {"model_infer", l_model_infer},
    {"model_infer_bytes", l_model_infer_bytes},
    {"model_infer_file", l_model_infer_file},
    {"model_load_mnist", l_model_load_mnist},
    {"model_pin", l_model_pin},
    {"model_preload", l_model_preload},
    {"model_preload_wait", l_model_preload_wait},
    {"model_unpin", l_model_unpin},
    {"model_bench", l_model_bench},
    {"model_load", l_model_load},
    {"model_swap", l_model_swap},
    /* GPU inference (M7 + M9) */
    {"gpu_run_mnist", l_gpu_run_mnist},
    {"gpu_set_mnist_input", l_gpu_set_mnist_input},
    {"gpu_set_mnist_input_fill", l_gpu_set_mnist_input_fill},
    /* Admin & telemetry suite (M2) — mutates global state */
    {"gpu_use_set", l_gpu_use_set},
    /* Admin & telemetry suite (M5) — model launch (instantiates) */
    {"model_launch", l_model_launch},
    /* Dynamic batching admin (#860). */
    {"infer_batch_mode", l_infer_batch_mode},
    {"infer_batch_config", l_infer_batch_config},
    {"infer_stress", l_infer_stress},
    /* Scheduler / task mutation */
    {"sched_set_policy", l_sched_set_policy},
#if defined(CONFIG_AI_SCHEDULER)
    /* AI decision-trace control (#880, sub-ticket of #61). Mutators
     * live in the admin lib because start/stop/clear alter recording
     * state. The stats getter is in the read-only lib above. */
    {"sched_aitrace_start", l_sched_aitrace_start},
    {"sched_aitrace_stop", l_sched_aitrace_stop},
    {"sched_aitrace_clear", l_sched_aitrace_clear},
    {"sched_aitrace_dump", l_sched_aitrace_dump},
#endif
    {"task_migrate", l_task_migrate},
    {"task_create", l_task_create},
    {"task_kill", l_task_kill},
    {"task_set_priority", l_task_set_priority},
    {"task_pin", l_task_pin},
    /* Eviction mutation */
    {"eviction_set_policy", l_eviction_set_policy},
    {"eviction_model_status", l_eviction_model_status},
    {"eviction_model_load", l_eviction_model_load},
    {"eviction_model_activate", l_eviction_model_activate},
    {"eviction_model_rollback", l_eviction_model_rollback},
    {"eviction_model_clear", l_eviction_model_clear},
    /* Scheduler runtime model mutation */
    {"sched_model_status", l_sched_model_status},
    {"sched_model_load", l_sched_model_load},
    {"sched_model_activate", l_sched_model_activate},
    {"sched_model_rollback", l_sched_model_rollback},
    {"sched_model_clear", l_sched_model_clear},
    /* Shell integration */
    {"shell_exec", l_shell_exec},
#if defined(ENABLE_NETWORKING)
    /* TCP shell daemon control */
    {"telnetd_start",    l_telnetd_start},
    {"telnetd_stop",     l_telnetd_stop},
    {"telnetd_kick",     l_telnetd_kick},
    {"telemetryd_start", l_telemetryd_start},
    {"telemetryd_stop",  l_telemetryd_stop},
    {"telemetryd_kick",  l_telemetryd_kick},
    {"http_get",         l_http_get},
#endif
    {NULL, NULL}
};

/**
 * Open the SLM library
 */
static void lua_push_slm_library(lua_State *L, bool admin)
{
    luaL_newlib(L, slm_lib_safe);

    /* String constants from build_info.h. slm.VERSION stays string-shaped
     * for legacy scripts; BUILD_STAMP and BUILD_SHA are new (#360). */
    lua_pushstring(L, SLMOS_VERSION);
    lua_setfield(L, -2, "VERSION");
    lua_pushstring(L, SLMOS_BUILD_STAMP);
    lua_setfield(L, -2, "BUILD_STAMP");
    lua_pushstring(L, SLMOS_BUILD_SHA);
    lua_setfield(L, -2, "BUILD_SHA");

    /* slm.camera — read-only backend on the safe surface. Admin
     * builds get the operator-tuning IMX219 register bindings
     * (imx219_set/get_gain, imx219_set/get_exposure) appended onto
     * the same namespace before the table is sealed onto slm.*. */
    luaL_newlib(L, slm_camera_lib);
    if (admin) {
        for (const luaL_Reg *r = slm_camera_lib_admin; r->name; r++) {
            lua_pushcfunction(L, r->func);
            lua_setfield(L, -2, r->name);
        }
    }
    /* Normalize-mode constants — exported on every surface so safe
     * builds can still pass the right enum to preprocess_mnist when
     * an admin previously captured a flat field. */
    lua_pushinteger(L, (lua_Integer)CAMERA_NORMALIZE_NONE);
    lua_setfield(L, -2, "NORMALIZE_NONE");
    lua_pushinteger(L, (lua_Integer)CAMERA_NORMALIZE_FLATFIELD_CENTER);
    lua_setfield(L, -2, "FLATFIELD_CENTER");
    lua_pushinteger(L, (lua_Integer)CAMERA_NORMALIZE_FLATFIELD_MAX);
    lua_setfield(L, -2, "FLATFIELD_MAX");
    lua_pushinteger(L, (lua_Integer)CAMERA_NORMALIZE_FLATFIELD_MID_EDGE);
    lua_setfield(L, -2, "FLATFIELD_MID_EDGE");
    lua_pushinteger(L, (lua_Integer)CAMERA_FLATFIELD_DIM);
    lua_setfield(L, -2, "FLATFIELD_DIM");
    /* camera_open's "cam_i2c not powered" code (#1235), the second
     * return of a failed open/capture. */
    lua_pushinteger(L, (lua_Integer)CAMERA_ERR_NOT_POWERED);
    lua_setfield(L, -2, "ERR_NOT_POWERED");
    /* The same condition as returned by the imx219_set_* setters, which
     * pass imx219 / tegra_i2c codes through. */
    lua_pushinteger(L, (lua_Integer)IMX219_ERR_NOT_POWERED);
    lua_setfield(L, -2, "IMX219_ERR_NOT_POWERED");
    lua_setfield(L, -2, "camera");

    if (admin) {
        for (const luaL_Reg *r = slm_lib_admin; r->name; r++) {
            lua_pushcfunction(L, r->func);
            lua_setfield(L, -2, r->name);
        }
#if !defined(PLATFORM_X86_64)
        /* Keep the Hailo bindings on the admin surface until the
         * device/backend concurrency contract is explicitly audited.
         * x86-64 builds skip the Hailo backend entirely. */
        luaL_newlib(L, slm_hailo_lib);
        lua_setfield(L, -2, "hailo");
#endif
    }
}

/* ============================================================================
 * Lua State Management
 * ============================================================================ */

static int lua_initialized = 0;

void lua_slm_init(void) {
    if (lua_initialized) return;
    lua_initialized = 1;
    shell_printf("Lua 5.4 scripting initialized\n");
}

#if defined(ENABLE_BOOT_TESTS)
void (*volatile lua_slm_alloc_hook_for_test)(void);
bool (*volatile lua_slm_alloc_fail_for_test)(void);
void (*volatile lua_slm_free_hook_for_test)(bool state_freed);
#endif

/* lua_Alloc on the shared heap; ud is the state's owner tag, so a killed
 * task's blocks can be found without the state (lua_task_release). */
static void *lua_slm_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    (void)osize;
#if defined(ENABLE_BOOT_TESTS)
    /* Lua relies on a shrink never failing. For a new block osize is a type
     * tag, not a size. */
    bool (*fail)(void) = lua_slm_alloc_fail_for_test;
    if (fail && nsize != 0 && (!ptr || nsize > osize) && fail()) return NULL;
    void (*free_hook)(bool) = nsize == 0 ? lua_slm_free_hook_for_test : NULL;
    if (free_hook) free_hook(false);
#endif
    if (nsize == 0) {
        const bool state_freed = lua_session_state_freed((uintptr_t)ud, ptr);
        (void)lua_heap_realloc(ptr, 0, (uint32_t)(uintptr_t)ud);
#if defined(ENABLE_BOOT_TESTS)
        if (free_hook) free_hook(state_freed);
#endif
        (void)state_freed;
        return NULL;
    }
    void *p = lua_heap_realloc(ptr, nsize, (uint32_t)(uintptr_t)ud);
#if defined(ENABLE_BOOT_TESTS)
    void (*hook)(void) = lua_slm_alloc_hook_for_test;
    if (hook && p && p != ptr) hook();
#endif
    return p;
}

/* luaL_newstate()'s panic and warning functions, which are private to
 * lauxlib.c. Warnings start off; warn("@on") and warn("@off") switch. */
static int lua_slm_panic(lua_State *L)
{
    const char *msg = (lua_type(L, -1) == LUA_TSTRING)
                          ? lua_tostring(L, -1)
                          : "error object is not a string";
    shell_printf("PANIC: unprotected error in call to Lua API (%s)\n", msg);
    return 0;   /* return to Lua to abort */
}

static void lua_slm_warn(void *ud, const char *msg, int tocont)
{
    struct lua_state_slot *slot = (struct lua_state_slot *)ud;
    if (!slot->warn_cont && !tocont && msg[0] == '@') {
        if (strcmp(msg, "@on") == 0) {
            slot->warn_on = 1;
        } else if (strcmp(msg, "@off") == 0) {
            slot->warn_on = 0;
        }
        return;
    }
    if (!slot->warn_on) return;
    shell_printf("%s%s%s", slot->warn_cont ? "" : "Lua warning: ", msg,
                 tocont ? "" : "\n");
    slot->warn_cont = tocont ? 1 : 0;
}

/* Outside a protected call a Lua error, a failed allocation included, ends
 * the calling task (lua_slm_panic, then abort()), and what the task holds
 * stays held: for lua-admin the shell lock (#1696). So everything here and
 * in lua_shell.c that can allocate runs under lua_pcall. */

/* lua_pcall body: open the libraries. Argument: the admin flag. */
static int lua_state_setup(lua_State *L)
{
    bool admin = lua_toboolean(L, 1);

    /* Keep this message alive: lua_pcall() creates it outside its own
     * protection when an error handler fails (luaD_seterrorobj). */
    lua_pushliteral(L, "error in error handling");
    (void)luaL_ref(L, LUA_REGISTRYINDEX);

    /* Open safe standard libraries */
    luaL_requiref(L, "_G", luaopen_base, 1);
    lua_pop(L, 1);

    luaL_requiref(L, "table", luaopen_table, 1);
    lua_pop(L, 1);

    luaL_requiref(L, "string", luaopen_string, 1);
    lua_pop(L, 1);

    luaL_requiref(L, "math", luaopen_math, 1);
    lua_pop(L, 1);

    /* Open SLM library. `slm` defaults to the concurrent-safe surface;
     * admin states explicitly opt into the global mutator bindings. */
    lua_push_slm_library(L, admin);
    lua_setglobal(L, "slm");

    /* Replace print with our version */
    lua_pushcfunction(L, l_print);
    lua_setglobal(L, "print");
    return 0;
}

static int lua_error_to_string(lua_State *L)
{
    (void)lua_tostring(L, 1);
    return 1;
}

/* The error message on top of the stack, or NULL if it is not a string or a
 * number. Safe outside a protected call, where lua_tostring() is not:
 * converting a number (error(42)) allocates. */
static const char *lua_error_text(lua_State *L)
{
    if (lua_type(L, -1) == LUA_TNUMBER) {
        lua_pushcfunction(L, lua_error_to_string);
        lua_insert(L, -2);
        (void)lua_pcall(L, 1, 1, 0);    /* leaves the text or its own error */
    }
    return lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
}

/* `ctx`: the Lua task the state belongs to, or NULL. */
static lua_State *lua_slm_newstate_mode(bool admin, struct lua_task_ctx *ctx) {
    if (!lua_initialized) {
        lua_slm_init();
    }

    struct lua_state_slot *slot = lua_state_slot_alloc(ctx);
    if (!slot) {
        shell_printf("Failed to allocate Lua state slot\n");
        return NULL;
    }
    lua_State *L = lua_newstate(lua_slm_alloc,
                                (void *)(uintptr_t)lua_state_slot_owner(slot));
    if (L == NULL) {
        shell_printf("Failed to create Lua state\n");
        lua_state_slot_release(slot);
        return NULL;
    }
    lua_atpanic(L, lua_slm_panic);
    lua_setwarnf(L, lua_slm_warn, slot);
    slot->L = L;
    *(struct lua_state_slot **)lua_getextraspace(L) = slot;

    lua_pushcfunction(L, lua_state_setup);
    lua_pushboolean(L, admin);
    if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
        const char *msg = lua_error_text(L);
        shell_printf("Failed to create Lua state: %s\n", msg ? msg : "(unknown)");
        lua_slm_close(L);
        return NULL;
    }
    return L;
}

lua_State *lua_slm_newstate(void) {
    return lua_slm_newstate_mode(false, NULL);
}

lua_State *lua_slm_newstate_admin(void) {
    return lua_slm_newstate_mode(true, NULL);
}

void lua_slm_close(lua_State *L) {
    if (L) {
        struct lua_state_slot *slot = lua_state_slot_from_state(L);
        /* Best-effort net for a second close, which is a caller's bug and
         * not supported: L is freed by then, so the slot pointer is read
         * from freed heap memory, and is NULL only until that is reused. */
        if (!slot) {
            return;
        }
        /* Release any Lua msg_subscribe refs owned by this state (#207)
         * before the state is closed — luaL_unref needs a live state. */
        lua_msg_subs_cleanup(L);
        *(struct lua_state_slot **)lua_getextraspace(L) = NULL;
        slot->closing = 1;
        lua_close(L);
        if (slot->closed_at != 0) {     /* objects of dropped finalizers */
            (void)lua_heap_free_owner(lua_state_slot_owner(slot));
        }
        /* Last: the slot is what a kill in lua_close() releases by, and
         * giving it back uncounts the state. The shared heap is reset only
         * with the last state: with Lua-defined tasks (#208) several are
         * live at once. */
        lua_state_slot_release(slot);
    }
}

int lua_slm_dostring(lua_State *L, const char *script) {
    if (!L) return -1;
    int saved_top = lua_gettop(L);
    int status = luaL_dostring(L, script);
    if (status != LUA_OK) {
        const char *msg = lua_error_text(L);
        shell_printf("Lua error: %s\n", msg ? msg : "(unknown)");
    }
    /* Restore stack to caller's view regardless of outcome: luaL_dostring
     * leaves either the results of the chunk or the error message, and
     * callers of this wrapper don't read them. */
    lua_settop(L, saved_top);
    return status;
}

int lua_slm_dofile(lua_State *L, const char *filename) {
    if (!L || !filename) return -1;
    int saved_top = lua_gettop(L);
    char resolved[VFS_MAX_PATH];

    if (shell_resolve_path(filename, resolved, sizeof(resolved)) < 0) {
        shell_printf("lua: path too long: %s\n", filename);
        return -1;
    }

    /* Read the script into a heap-allocated buffer. We previously used
     * `char buf[32768]` on the shell task's stack, which silently caused
     * #601 Bug B: the shell task's 64 KB stack OVERFLOWED into the
     * adjacent net_pump task's stack region (no guard pages between
     * task stacks). The overflow wrote Lua source bytes onto net_pump's
     * saved-LR slots, making the next ret in net_pump panic with a
     * PC alignment fault to a string-literal address. PMM-backed
     * allocation moves the 32 KB out of the stack entirely so shell's
     * call chain only consumes its actual frame size. */
    const size_t buf_size = 32768u;
    const size_t buf_pages = (buf_size + 4095u) / 4096u;  /* 8 pages */
    char *buf = (char *)pmm_alloc_pages(buf_pages);
    if (!buf) {
        shell_printf("lua: out of memory loading %s\n", resolved);
        return -1;
    }

    int len = vfs_read_path(resolved, buf, buf_size - 1, 0);
    if (len < 0) {
        shell_printf("lua: cannot open %s\n", resolved);
        pmm_free_pages(buf, buf_pages);
        return -1;
    }
    if (len >= (int)buf_size - 1) {
        shell_printf("lua: %s exceeds %d bytes\n", resolved, (int)buf_size - 1);
        pmm_free_pages(buf, buf_pages);
        return -1;
    }
    buf[len] = '\0';

    int status = luaL_loadbufferx(L, buf, (size_t)len, resolved, NULL);
    if (status == LUA_OK) {
        status = lua_pcall(L, 0, LUA_MULTRET, 0);
    }
    if (status != LUA_OK) {
        const char *msg = lua_error_text(L);
        shell_printf("Lua error: %s\n", msg ? msg : "(unknown)");
    }
    lua_settop(L, saved_top);
    pmm_free_pages(buf, buf_pages);
    return status;
}

const char *lua_slm_geterror(lua_State *L) {
    return lua_gettop(L) > 0 ? lua_error_text(L) : NULL;
}

/* ============================================================================
 * REPL (Read-Eval-Print Loop)
 * ============================================================================ */

#define REPL_BUFFER_SIZE 256

void lua_slm_repl(lua_State *L) {
    char buffer[REPL_BUFFER_SIZE];
    int pos = 0;

    shell_printf("Lua 5.4 REPL - type 'exit' to quit\n");
    shell_printf(">>> ");

    while (1) {
        int c = shell_getc();
        if (c < 0) break;               /* the session closed (#1695) */

        if (c == '\r' || c == '\n') {
            shell_printf("\n");
            buffer[pos] = '\0';

            /* Check for exit command */
            if (pos == 4 && buffer[0] == 'e' && buffer[1] == 'x' &&
                buffer[2] == 'i' && buffer[3] == 't') {
                shell_printf("Exiting Lua REPL\n");
                break;
            }

            /* Check for Ctrl+D (EOF) */
            if (pos == 0) {
                /* Empty line - just show prompt again */
                shell_printf(">>> ");
                continue;
            }

            /* Execute the line */
            lua_slm_dostring(L, buffer);

            /* Reset for next line */
            pos = 0;
            shell_printf(">>> ");
        } else if (c == 0x03) {
            /* Ctrl+C - cancel current line */
            shell_printf("^C\n>>> ");
            pos = 0;
        } else if (c == 0x04) {
            /* Ctrl+D - exit */
            shell_printf("^D\nExiting Lua REPL\n");
            break;
        } else if (c == 0x7f || c == 0x08) {
            /* Backspace */
            if (pos > 0) {
                pos--;
                shell_printf("\b \b");
            }
        } else if (c >= 32 && c < 127 && pos < REPL_BUFFER_SIZE - 1) {
            /* Printable character */
            buffer[pos++] = (char)c;
            shell_putc((char)c);
        }
    }
}
