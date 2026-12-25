/*
 * test_lua_task_kill.c - a killed Lua task gives back what it held (#1555).
 *
 * slm.task_create() runs a Lua function in its own kernel task with its own
 * lua_State. The task holds one of LUA_TASK_MAX_CTX (16) contexts, a page
 * of bytecode, a lua_State slot (its router mailbox), its count in the
 * live-state counter that gates heap_reset(), its blocks in the 1 MB shared
 * Lua heap, and its message subscriptions. A kill ends the task without
 * running the rest of lua_task_entry(), so the release cannot depend on it.
 *
 * Each test counts those resources before and after (lua_slm_usage_for_test,
 * pmm_get_free_pages) and expects the same numbers:
 *
 *   - test_lua_task_end_releases: control, the function returns;
 *   - test_lua_kill_never_ran: killed while queued, before its first run
 *     (no lua_State yet);
 *   - test_lua_kill_sleeping: killed in slm.sleep (shell `kill` path);
 *   - test_lua_kill_ready: killed while queued on CPU 0 after it ran;
 *   - test_lua_kill_running: killed while it runs on CPU 1;
 *   - test_lua_kill_at_exit: killed at varying points from its creation to
 *     its normal end, so the kill meets state creation, the script, the
 *     normal release and the exit. The range is widened or narrowed until
 *     some tasks were killed and some had ended;
 *   - test_lua_end_context_reused: a task that returned has released its
 *     context, but its kernel task is not reclaimed yet when the next Lua
 *     task takes the context. Reclaiming the first must not release what
 *     the second holds;
 *   - test_lua_kill_churn: 40 spawns and kills in a row all get a task;
 *   - test_lua_kill_no_finalizers: the killed script has a __gc finalizer
 *     that publishes and sleeps. It runs when the function returns and must
 *     not run for a kill, whose release can be inside schedule();
 *   - test_lua_kill_mid_alloc: killed inside the Lua allocator, after the
 *     old block of a growing table is freed and before Lua stores the new
 *     pointer. lua_close() on that state would free the old block again and
 *     lose the new one;
 *   - test_lua_heap_release_time: lua_heap_free_owner() on a heap split into
 *     the most blocks it can hold; prints how long IRQs stay masked;
 *   - test_lua_close_twice: a second lua_slm_close() right after the first
 *     does nothing (a best-effort net, not a supported use);
 *   - test_lua_oom_*: not kills: each Lua allocation of a state's set-up, of
 *     the `lua` commands and of error printing fails in turn (#1696);
 *   - test_lua_callback_*: message callbacks that yield, sleep or read input
 *     (#1697), one of them killed while its callback sleeps. Here and not in
 *     test_lua.c, which x86-64 does not build;
 *   - test_session_closed_*: the task of a remote session ends once its
 *     client is gone, whatever script it runs (#1695).
 *
 * Exactly once: every test also fails if a context was released while not in
 * use (idle_releases), which is what a second release of a finished task is
 * as long as the context has not been claimed again. A second release after
 * that takes the new task's resources; test_lua_end_context_reused covers it.
 *
 * One admin state stays open through each measurement, so the live-state
 * counter never reaches 0 and heap_reset() cannot hide a leak of heap
 * blocks. Each test prints one summary line ("lua-kill ...").
 */

#include "unity.h"
#include "test_harness.h"
#include "test_wait.h"
#include "../include/task.h"
#include "../include/sched.h"
#include "../include/smp.h"
#include "../include/timer.h"
#include "../include/pmm.h"
#include "../include/uart.h"
#include "../include/kprintf.h"
#include "../include/lua_slm.h"
#include "../include/net.h"
#include "../include/shell.h"
#include "../include/shell_io.h"
#include "../include/shell_session.h"
#include "../include/string.h"
#include "shell_internal.h"
/* As the lua library target is built (see test_s5_l6.c). */
#define LUA_USE_C89 1
#define LUA_32BITS 1
#define LUAI_MAXSTACK 15000
#include "../lib/lua/src/lua.h"
#include "../lib/lua/src/lauxlib.h"
#include "../lib/lua/src/ldo.h"         /* luaD_pcall, wrapped below */

#include <stdbool.h>
#include <stdint.h>

#if defined(ENABLE_BOOT_TESTS)

#define LK_KILLS        3u      /* per state test: 4 of them stay under 16 */
#define LK_END_SPAWNS   20u
#define LK_CHURN        40u     /* > 2 * LUA_TASK_MAX_CTX */
#define LK_EXIT_SPAWNS  64u     /* per round */
#define LK_EXIT_ROUNDS  6u
#define LK_REUSE_TRIES  20u

struct lk_usage {
    struct lua_slm_usage lua;
    size_t free_pages;
};

static lua_State *lk_guard;     /* keeps the live-state count above 0 */
static lua_State *lk_L;         /* the spawning and killing state */

static void lk_measure(struct lk_usage *u)
{
    lua_slm_usage_for_test(&u->lua);
    u->free_pages = pmm_get_free_pages();
}

static bool lk_same(const struct lua_slm_usage *a, const struct lua_slm_usage *b)
{
    return a->task_ctxs == b->task_ctxs && a->state_slots == b->state_slots &&
           a->states == b->states && a->msg_subs == b->msg_subs &&
           a->router_subs == b->router_subs && a->heap_bytes == b->heap_bytes;
}

static bool lk_is_back(void *ctx)
{
    const struct lk_usage *base = ctx;
    struct lk_usage now;
    lk_measure(&now);
    return lk_same(&now.lua, &base->lua) && now.free_pages >= base->free_pages;
}

/* Guard state first, then the baseline, then the spawner: lk_end() closes
 * the spawner, so its own heap use is not in the comparison. */
static void lk_begin(struct lk_usage *base)
{
    lk_guard = lua_slm_newstate_admin();
    TEST_ASSERT_NOT_NULL(lk_guard);
    lk_measure(base);
    lk_L = lua_slm_newstate_admin();
    TEST_ASSERT_NOT_NULL_MESSAGE(lk_L, "no lua_State for the spawner");
}

static void lk_close_all(void)
{
    if (lk_L) {
        lua_slm_close(lk_L);
        lk_L = NULL;
    }
    if (lk_guard) {
        lua_slm_close(lk_guard);
        lk_guard = NULL;
    }
}

/* Wait for everything to be back (the last release can run in the run-queue
 * zombie reaper of another CPU, just after the kill returned), print the
 * summary line, then fail on the first resource that is not. */
static void lk_end(const char *name, uint32_t n, uint32_t bad_setup,
                   uint32_t bad_kill, struct lk_usage *base)
{
    lua_slm_close(lk_L);
    lk_L = NULL;
    long long waited = test_wait_until(name, lk_is_back, base, TEST_WAIT_S(2));
    struct lk_usage now;
    lk_measure(&now);
    uart_printf("  lua-kill %s: tasks=%u bad_setup=%u bad_kill=%u leaked: "
                "ctxs=%d state_slots=%d states=%d subs=%d router_subs=%d "
                "heap_bytes=%d pages=%d back=%d idle_releases=%d\n",
                name, n, bad_setup, bad_kill,
                (int)now.lua.task_ctxs - (int)base->lua.task_ctxs,
                (int)now.lua.state_slots - (int)base->lua.state_slots,
                (int)now.lua.states - (int)base->lua.states,
                (int)now.lua.msg_subs - (int)base->lua.msg_subs,
                (int)now.lua.router_subs - (int)base->lua.router_subs,
                (int)now.lua.heap_bytes - (int)base->lua.heap_bytes,
                (int)((long)base->free_pages - (long)now.free_pages),
                waited >= 0,
                (int)(now.lua.idle_releases - base->lua.idle_releases));
    lk_close_all();
    TEST_ASSERT_TRUE_MESSAGE(now.lua.idle_releases == base->lua.idle_releases,
                             "a Lua task's context was released twice (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(now.lua.task_ctxs == base->lua.task_ctxs,
                             "killed Lua tasks kept their context slots (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(now.lua.state_slots == base->lua.state_slots,
                             "killed Lua tasks kept their lua_State slots (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(now.lua.states == base->lua.states,
                             "killed Lua tasks are still in the live-state count (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(now.lua.msg_subs == base->lua.msg_subs,
                             "killed Lua tasks kept their subscriptions (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(now.lua.router_subs == base->lua.router_subs,
                             "the router still delivers to killed Lua tasks (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(now.lua.heap_bytes == base->lua.heap_bytes,
                             "Lua heap use did not return to the baseline (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(waited >= 0,
                             "free pages did not return to the baseline (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(bad_setup == 0, "a Lua task did not start as set up");
    TEST_ASSERT_TRUE_MESSAGE(bad_kill == 0, "a kill was refused");
}

/* Run `code` (which sets the global `tid`) in the spawner; the new task id,
 * or 0 when the script failed or task_create returned nil. */
static uint32_t lk_spawn(const char *code)
{
    lua_pushnil(lk_L);
    lua_setglobal(lk_L, "tid");
    if (lua_slm_dostring(lk_L, code) != 0) {
        return 0;
    }
    lua_getglobal(lk_L, "tid");
    uint32_t id = (uint32_t)lua_tointeger(lk_L, -1);
    lua_pop(lk_L, 1);
    return id;
}

/* slm.task_kill(id) from the spawner. */
static bool lk_lua_kill(uint32_t id)
{
    lua_getglobal(lk_L, "slm");
    lua_getfield(lk_L, -1, "task_kill");
    lua_pushinteger(lk_L, (lua_Integer)id);
    bool ok = lua_pcall(lk_L, 1, 1, 0) == LUA_OK && lua_toboolean(lk_L, -1);
    lua_pop(lk_L, 2);
    return ok;
}

/* The shell's `kill <id>`. */
static bool lk_shell_kill(uint32_t id)
{
    char num[12];
    (void)uart_snprintf(num, sizeof(num), "%u", id);
    char verb[] = "kill";
    char *argv[2] = { verb, num };
    return cmd_kill(2, argv) == 0;
}

/* ---------- What a spawned task is waited for ---------- */

struct lk_wait {
    uint32_t id;
    uint32_t subs;      /* subscriptions the script has made by then */
};

static uint32_t lk_subs(void)
{
    struct lua_slm_usage u;
    lua_slm_usage_for_test(&u);
    return u.msg_subs;
}

static bool lk_is_sleeping(void *ctx)
{
    struct lk_wait *w = ctx;
    struct task *t = task_get(w->id);
    return t && __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED &&
           __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0 &&
           t->wait_kind == TASK_WAIT_SLEEP && lk_subs() >= w->subs;
}

/* Queued on CPU 0, which runs this test: it stays so until a yield. */
static bool lk_is_ready_cpu0(void *ctx)
{
    struct lk_wait *w = ctx;
    struct task *t = task_get(w->id);
    return t && __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_READY &&
           __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0 &&
           t->assigned_cpu == 0 && lk_subs() >= w->subs;
}

static bool lk_is_running_cpu1(void *ctx)
{
    struct lk_wait *w = ctx;
    struct task *t = task_get(w->id);
    return t && __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_RUNNING &&
           __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) != 0 &&
           t->assigned_cpu == 1 && lk_subs() >= w->subs;
}

static bool lk_has_ended(void *ctx)
{
    struct lk_wait *w = ctx;
    struct task *t = task_get(w->id);
    return !t || __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED;
}

/* Wait for a task to end by itself, then reclaim its slot and stack: the
 * reaper of the CPU it ran on does that only at that CPU's next schedule(),
 * which an idle CPU may not reach within the test's bounds. */
static bool lk_wait_end(const char *what, uint32_t id)
{
    struct lk_wait w = { .id = id };
    if (id == 0 || test_wait_until(what, lk_has_ended, &w, TEST_WAIT_S(2)) < 0) {
        return false;
    }
    struct task *t = task_get(id);
    if (t) {
        uint32_t gen = t->generation;
        if (t->id == id) {
            (void)task_destroy_gen(t, gen);
        }
    }
    return true;
}

/* Spawn, wait for `state`, kill; LK_KILLS times. */
static void lk_kill_in_state(const char *name, const char *code,
                             test_wait_cond_t state, bool (*kill)(uint32_t))
{
    struct lk_usage base;
    lk_begin(&base);
    uint32_t bad_setup = 0, bad_kill = 0;
    for (uint32_t i = 0; i < LK_KILLS; i++) {
        struct lk_wait w = { .id = 0, .subs = lk_subs() + 1u };
        w.id = lk_spawn(code);
        if (w.id == 0) {
            bad_setup++;
            break;
        }
        if (test_wait_until(name, state, &w, TEST_WAIT_S(2)) < 0) {
            bad_setup++;
        }
        if (!kill(w.id)) {
            bad_kill++;
        }
    }
    lk_end(name, LK_KILLS, bad_setup, bad_kill, &base);
}

/* ---------- Tests ---------- */

static void test_lua_task_end_releases(void)
{
    struct lk_usage base;
    lk_begin(&base);
    uint32_t bad_setup = 0;
    for (uint32_t i = 0; i < LK_END_SPAWNS; i++) {
        uint32_t id = lk_spawn(
            "tid = slm.task_create('lk_end', function()\n"
            "  slm.msg_subscribe('/lk/end', function() end)\n"
            "end)");
        if (!lk_wait_end("lk_end", id)) {
            bad_setup++;
        }
    }
    lk_end("end", LK_END_SPAWNS, bad_setup, 0, &base);
}

static void lk_relax(void)
{
#if defined(PLATFORM_X86_64)
    __asm__ volatile("pause" ::: "memory");
#else
    __asm__ volatile("yield" ::: "memory");
#endif
}

static volatile uint32_t lk_hold_stop;
static volatile int lk_holding;

/* Occupies its CPU without calling schedule(). */
static void lk_holder(void *arg)
{
    (void)arg;
    __atomic_fetch_add(&lk_holding, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&lk_hold_stop, __ATOMIC_ACQUIRE)) {
        lk_relax();
    }
}

static void test_lua_kill_never_ran(void)
{
    struct lk_usage base;
    lk_begin(&base);
    /* Hold every other CPU, and do not yield between spawn and kill, so
     * the new task stays queued wherever it was placed. */
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = 0;
    __atomic_store_n(&lk_hold_stop, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&lk_holding, 0, __ATOMIC_RELEASE);
    for (uint32_t c = 1; c < cpu_count && c < MAX_CPUS; c++) {
        hold[n_hold] = task_create_with_priority("lk_hold", lk_holder, NULL,
                                                 TASK_PRIORITY_HIGH);
        if (hold[n_hold]) {
            task_set_affinity(hold[n_hold], c);
            scheduler_add_task_to_cpu(hold[n_hold], c);
            n_hold++;
        }
    }
    long long held = test_wait_int_at_least("lk holders", &lk_holding,
                                            (int)cpu_count - 1, TEST_WAIT_S(2));
    uint32_t bad_setup = held < 0 ? 1u : 0u;
    uint32_t bad_kill = 0;
    struct lua_slm_usage u0, u1;
    lua_slm_usage_for_test(&u0);
    for (uint32_t i = 0; i < LK_KILLS; i++) {
        irq_flags_t flags = irq_save();     /* no tick on this CPU either */
        uint32_t id = lk_spawn("tid = slm.task_create('lk_new', function() end)");
        struct task *t = id ? task_get(id) : NULL;
        bool queued = t && t->state == TASK_READY && t->switches == 0;
        bool killed = t && lk_lua_kill(id);
        irq_restore(flags);
        bad_setup += queued ? 0u : 1u;
        bad_kill += killed ? 0u : 1u;
    }
    lua_slm_usage_for_test(&u1);
    if (u1.state_slots != u0.state_slots) {
        bad_setup++;                        /* one ran after all */
    }
    __atomic_store_n(&lk_hold_stop, 1u, __ATOMIC_RELEASE);
    for (uint32_t i = 0; i < n_hold; i++) {
        (void)test_wait_task_terminated("lk_hold", hold[i], TEST_WAIT_S(2));
        task_destroy(hold[i]);
    }
    lk_end("never_ran", LK_KILLS, bad_setup, bad_kill, &base);
}

static void test_lua_kill_sleeping(void)
{
    lk_kill_in_state("sleeping",
        "tid = slm.task_create('lk_sleep', function()\n"
        "  slm.msg_subscribe('/lk/sleep', function() end)\n"
        "  slm.sleep(600000)\n"
        "end)",
        lk_is_sleeping, lk_shell_kill);
}

static void test_lua_kill_ready(void)
{
    /* The sleep is for the pin: a pinned task moves when it is next
     * queued, and one that runs alone on another CPU never is. */
    lk_kill_in_state("ready",
        "tid = slm.task_create('lk_ready', function()\n"
        "  slm.msg_subscribe('/lk/ready', function() end)\n"
        "  slm.sleep(20)\n"
        "  while true do slm.yield() end\n"
        "end)\n"
        "slm.task_pin(tid, 0)",
        lk_is_ready_cpu0, lk_lua_kill);
}

static void test_lua_kill_running(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
        return;
    }
    /* Allocates as it runs, so the kill can land in the middle of it. */
    lk_kill_in_state("running",
        "tid = slm.task_create('lk_run', function()\n"
        "  slm.msg_subscribe('/lk/run', function() end)\n"
        "  slm.sleep(20)\n"
        "  while true do\n"
        "    local t = {}\n"
        "    for i = 1, 50 do t[i] = { 'x' .. i } end\n"
        "    slm.yield()\n"
        "  end\n"
        "end)\n"
        "slm.task_pin(tid, 1)",
        lk_is_running_cpu1, lk_lua_kill);
}

/* Spawn LK_EXIT_SPAWNS tasks; kill the i-th one i/LK_EXIT_SPAWNS of `span`
 * after its creation. */
static void lk_exit_round(const char *code, uint64_t span, uint32_t *killed,
                          uint32_t *ended, uint32_t *bad_setup)
{
    for (uint32_t i = 0; i < LK_EXIT_SPAWNS && *bad_setup == 0; i++) {
        uint32_t id = lk_spawn(code);
        if (id == 0) {
            (*bad_setup)++;
            break;
        }
        uint64_t from = timer_get_count();
        uint64_t delay = span * (i + 1u) / LK_EXIT_SPAWNS;
        while (timer_get_count() - from < delay) {
            yield();
        }
        if (lk_lua_kill(id)) {
            (*killed)++;
        } else {
            (*ended)++;         /* finished first: its own release */
            if (!lk_wait_end("lk_exit", id)) {
                (*bad_setup)++;
            }
        }
    }
}

static void test_lua_kill_at_exit(void)
{
    struct lk_usage base;
    lk_begin(&base);
    uint32_t killed = 0, ended = 0, bad_setup = 0, rounds = 0;
    /* One task run to its end first: the span the kills are spread over. */
    const char *code = "tid = slm.task_create('lk_exit', function()\n"
                       "  local t = {}\n"
                       "  for i = 1, 20 do t[i] = { 'x' .. i } end\n"
                       "end)";
    uint32_t first = lk_spawn(code);
    uint64_t t0 = timer_get_count();
    if (!lk_wait_end("lk_exit", first)) {
        bad_setup++;
    }
    uint64_t span = timer_get_count() - t0;
    /* The first run can be shorter or longer than the later ones: change
     * the range until it takes in both outcomes. */
    while (rounds < LK_EXIT_ROUNDS && bad_setup == 0 &&
           (killed == 0 || ended == 0)) {
        if (rounds != 0) {
            span = killed == 0 ? span / 2u : span * 2u;
        }
        rounds++;
        lk_exit_round(code, span, &killed, &ended, &bad_setup);
    }
    uart_printf("  lua-kill at_exit: span_us=%u rounds=%u killed=%u ended=%u\n",
                (uint32_t)(span * 1000000u / timer_get_frequency()), rounds,
                killed, ended);
    lk_end("at_exit", rounds * LK_EXIT_SPAWNS, bad_setup, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(killed > 0, "no kill landed before the exit");
    TEST_ASSERT_TRUE_MESSAGE(ended > 0, "no task ended before its kill");
}

static void test_lua_kill_churn(void)
{
    struct lk_usage base;
    lk_begin(&base);
    uint32_t bad_setup = 0, bad_kill = 0, i;
    for (i = 0; i < LK_CHURN; i++) {
        struct lk_wait w = { 0 };
        w.id = lk_spawn("tid = slm.task_create('lk_churn', function()\n"
                        "  slm.sleep(600000)\n"
                        "end)");
        if (w.id == 0) {
            uart_printf("  lua-kill churn: slm.task_create returned nil at "
                        "spawn %u of %u\n", i + 1u, LK_CHURN);
            bad_setup++;
            break;
        }
        if (test_wait_until("lk_churn", lk_is_sleeping, &w, TEST_WAIT_S(2)) < 0) {
            uart_printf("  lua-kill churn: task %u of %u did not reach its "
                        "sleep\n", i + 1u, LK_CHURN);
            bad_setup++;
        }
        /* A task that could not start has ended by itself. */
        if (task_get(w.id) && !lk_lua_kill(w.id)) {
            bad_kill++;
        }
        if (bad_setup) {
            break;
        }
    }
    lk_end("churn", i, bad_setup, bad_kill, &base);
}

/* ---------- Finalizers ---------- */

/* Deliver what is queued for the spawner; its global `fin` counts. */
static int lk_finalizers_seen(void)
{
    (void)lua_slm_dostring(lk_L, "slm.msg_drain()");
    lua_getglobal(lk_L, "fin");
    int n = (int)lua_tointeger(lk_L, -1);
    lua_pop(lk_L, 1);
    return n;
}

/* slm.msg_publish returns only once the subscriber has taken the message. */
static bool lk_drained_and_ended(void *ctx)
{
    (void)lk_finalizers_seen();
    return lk_has_ended(ctx);
}

#define LK_GC_BODY                                                         \
    "  keep = setmetatable({}, { __gc = function()\n"                      \
    "    slm.msg_publish('/lk/gc', 'x')\n"                                 \
    "    slm.sleep(50)\n"                                                  \
    "  end })\n"

static void test_lua_kill_no_finalizers(void)
{
    struct lk_usage base;
    lk_begin(&base);
    uint32_t bad_setup = 0, bad_kill = 0;
    if (lua_slm_dostring(lk_L, "fin = 0\n"
            "assert(slm.msg_subscribe('/lk/gc', function() fin = fin + 1 end))") != 0) {
        bad_setup++;
    }

    /* Control: the function returns, the finalizer runs. */
    struct lk_wait w = { 0 };
    w.id = lk_spawn("tid = slm.task_create('lk_gc', function()\n" LK_GC_BODY "end)");
    if (w.id == 0 ||
        test_wait_until("lk_gc end", lk_drained_and_ended, &w, TEST_WAIT_S(2)) < 0 ||
        !lk_wait_end("lk_gc end", w.id)) {
        bad_setup++;
    }
    int fin_end = lk_finalizers_seen();

    for (uint32_t i = 0; i < LK_KILLS; i++) {
        w.id = lk_spawn("tid = slm.task_create('lk_gc', function()\n" LK_GC_BODY
                        "  slm.sleep(600000)\n"
                        "end)");
        if (w.id == 0 ||
            test_wait_until("lk_gc", lk_is_sleeping, &w, TEST_WAIT_S(2)) < 0) {
            bad_setup++;
            break;
        }
        if (!lk_lua_kill(w.id)) {
            bad_kill++;
        }
    }
    int fin_kill = lk_finalizers_seen() - fin_end;
    uart_printf("  lua-kill no_finalizers: run at end=%d at kill=%d\n",
                fin_end, fin_kill);
    lk_end("no_finalizers", LK_KILLS, bad_setup, bad_kill, &base);
    TEST_ASSERT_TRUE_MESSAGE(fin_end == 1, "the finalizer did not run at a normal end");
    TEST_ASSERT_TRUE_MESSAGE(fin_kill == 0, "a killed task's finalizer ran");
}

/* ---------- Context claimed again before the task is reclaimed ---------- */

/*
 * Spawn a task that returns on CPU 0, and come back with IRQs masked while it
 * is this CPU's zombie: CPU 0 reclaims it at its next schedule(), so it stays
 * as it is until this task yields or opens IRQs. The task is woken here, with
 * IRQs masked, and not by its sleep running out: the tick that wakes it would
 * also switch to it, and the next yield() would reclaim it. NULL (IRQs as
 * before) when it ran into another switch on CPU 0 all the same.
 */
static struct task *lk_end_unreaped(void **ctx, irq_flags_t *flags,
                                    uint32_t *bad_setup)
{
    struct lk_wait w = { 0 };
    w.id = lk_spawn("tid = slm.task_create('lk_first', function()\n"
                    "  slm.sleep(600000)\n"
                    "end)\n"
                    "slm.task_pin(tid, 0)");
    if (w.id == 0 ||
        test_wait_until("lk_first", lk_is_sleeping, &w, TEST_WAIT_S(2)) < 0) {
        (*bad_setup)++;
        return NULL;
    }
    struct task *t = task_get(w.id);
    *ctx = t->cleanup_arg;
    *flags = irq_save();
    task_sleep_wake(t);
    uint64_t t0 = timer_get_count();
    while (!lk_has_ended(&w) && timer_get_count() - t0 < timer_get_frequency()) {
        yield();
    }
    if (sched_cpu_rq(0)->zombie == t && t->id == w.id &&
        t->state == TASK_TERMINATED) {
        return t;
    }
    irq_restore(*flags);
    if (!lk_wait_end("lk_first", w.id)) {
        (*bad_setup)++;
    }
    return NULL;
}

static void test_lua_end_context_reused(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
        return;
    }
    struct lk_usage base;
    lk_begin(&base);
    uint32_t bad_setup = 0, tries = 0;
    if (lua_slm_dostring(lk_L, "fin = 0\n"
            "assert(slm.msg_subscribe('/lk/reuse', function() fin = fin + 1 end))") != 0) {
        bad_setup++;
    }

    void *ctx = NULL;
    irq_flags_t flags = 0;
    struct task *first = NULL;
    while (!first && tries < LK_REUSE_TRIES && bad_setup == 0) {
        tries++;
        first = lk_end_unreaped(&ctx, &flags, &bad_setup);
    }
    bool same_ctx = false, intact = false;
    int ran_on = 0;
    if (first) {
        /* IRQs are masked and nothing here yields until `first` is gone. */
        struct lk_wait w = { .id = 0, .subs = lk_subs() + 1u };
        w.id = lk_spawn("tid = slm.task_create('lk_second', function()\n"
                        "  slm.msg_subscribe('/lk/second', function() end)\n"
                        "  local t = {}\n"
                        "  for i = 1, 50 do t[i] = { 'x' .. i } end\n"
                        "  slm.sleep(600000)\n"
                        "  for i = 1, 50 do assert(t[i][1] == 'x' .. i) end\n"
                        "  slm.msg_publish('/lk/reuse', 'x')\n"
                        "end)\n"
                        "slm.task_pin(tid, 1)");
        uint64_t t0 = timer_get_count();
        bool parked = false;
        while (!parked && w.id != 0 &&
               timer_get_count() - t0 < 2u * timer_get_frequency()) {
            parked = lk_is_sleeping(&w);
            lk_relax();
        }
        struct task *second = w.id ? task_get(w.id) : NULL;
        same_ctx = second && second->cleanup_arg == ctx;
        struct lua_slm_usage u0, u1;
        lua_slm_usage_for_test(&u0);
        bool destroyed = task_destroy_gen(first, first->generation) != 0;
        lua_slm_usage_for_test(&u1);
        irq_restore(flags);

        intact = lk_same(&u0, &u1);
        uart_printf("  lua-kill context_reused: tries=%u same_ctx=%d parked=%d "
                    "second holds before/after: ctxs=%u/%u state_slots=%u/%u "
                    "subs=%u/%u heap_bytes=%u/%u\n",
                    tries, same_ctx, parked, u0.task_ctxs, u1.task_ctxs,
                    u0.state_slots, u1.state_slots, u0.msg_subs, u1.msg_subs,
                    u0.heap_bytes, u1.heap_bytes);
        bad_setup += parked && destroyed ? 0u : 1u;
        if (second && intact && parked) {
            task_sleep_wake(second);
            if (test_wait_until("lk_second", lk_drained_and_ended, &w,
                                TEST_WAIT_S(2)) < 0 ||
                !lk_wait_end("lk_second", w.id)) {
                bad_setup++;
            }
            ran_on = lk_finalizers_seen();
        }
        if (task_get(w.id)) {
            (void)lk_lua_kill(w.id);    /* its memory may be gone: not woken */
        }
    }
    lk_end("context_reused", 2, 0, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(first != NULL, "no task was caught ended and not reclaimed");
    TEST_ASSERT_TRUE_MESSAGE(same_ctx, "the second task did not get the first one's context");
    TEST_ASSERT_TRUE_MESSAGE(intact, "reclaiming an ended Lua task released the "
                                     "context's next task (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(bad_setup == 0, "a Lua task did not start or end as set up");
    TEST_ASSERT_TRUE_MESSAGE(ran_on == 1, "the second task did not run to its end");
}

static void test_lua_close_twice(void)
{
    struct lk_usage base;
    lk_begin(&base);
    lua_State *L = lua_slm_newstate_admin();
    struct lua_slm_usage u0 = { 0 }, u1 = { 0 };
    if (L) {
        lua_slm_close(L);
        lua_slm_usage_for_test(&u0);
        lua_slm_close(L);       /* nothing has allocated in between */
        lua_slm_usage_for_test(&u1);
    }
    lk_end("close_twice", 1, L ? 0u : 1u, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(lk_same(&u0, &u1), "the second close released something");
}

/* ---------- Kill inside the allocator ---------- */

static volatile uint32_t lk_park_id;        /* the task to stop, 0 = none */
static volatile uint32_t lk_park_after;     /* allocations to let pass */

static void lk_alloc_hook(void)
{
    struct task *self = task_current();
    if (!self || self->id != __atomic_load_n(&lk_park_id, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (__atomic_load_n(&lk_park_after, __ATOMIC_ACQUIRE) != 0) {
        __atomic_fetch_sub(&lk_park_after, 1u, __ATOMIC_ACQ_REL);
        return;
    }
    task_sleep_ms(600000);                  /* killed here */
}

static void test_lua_kill_mid_alloc(void)
{
    struct lk_usage base;
    lk_begin(&base);
    uint32_t bad_setup = 0, bad_kill = 0;
    const uint32_t kills = 24u;
    lua_slm_alloc_hook_for_test = lk_alloc_hook;
    for (uint32_t i = 0; i < kills; i++) {
        __atomic_store_n(&lk_park_id, 0u, __ATOMIC_RELEASE);
        /* Each round stops a different allocation of the loop: new tables
         * and strings, and array parts that grow (old block freed). */
        __atomic_store_n(&lk_park_after, i, __ATOMIC_RELEASE);
        struct lk_wait w = { 0 };
        w.id = lk_spawn("tid = slm.task_create('lk_alloc', function()\n"
                        "  slm.sleep(20)\n"
                        "  while true do\n"
                        "    local t = {}\n"
                        "    for i = 1, 50 do t[i] = { 'x' .. i } end\n"
                        "  end\n"
                        "end)");
        __atomic_store_n(&lk_park_id, w.id, __ATOMIC_RELEASE);
        if (w.id == 0) {
            bad_setup++;
            break;
        }
        /* Past its own sleep: the hook has counted down and parked it. */
        bool parked = false;
        uint64_t t0 = timer_get_count();
        while (!parked && timer_get_count() - t0 < 2u * timer_get_frequency()) {
            parked = __atomic_load_n(&lk_park_after, __ATOMIC_ACQUIRE) == 0 &&
                     lk_is_sleeping(&w) &&
                     timer_get_count() - t0 > timer_get_frequency() / 1000u * 60u;
            yield();
        }
        bad_setup += parked ? 0u : 1u;
        bad_kill += lk_lua_kill(w.id) ? 0u : 1u;
    }
    lua_slm_alloc_hook_for_test = NULL;
    __atomic_store_n(&lk_park_id, 0u, __ATOMIC_RELEASE);
    lk_end("mid_alloc", kills, bad_setup, bad_kill, &base);
}

/* ---------- Time with IRQs masked ---------- */

#define LK_TIME_OWNER   0xFFFFu     /* no lua_State slot has this tag */
#define LK_TIME_ROUNDS  5u
#define LK_TIME_MAX_US  10000u      /* one tick; real values are far below */

static void test_lua_heap_release_time(void)
{
    size_t used0 = lua_heap_used_for_test();
    uint64_t freq = timer_get_frequency();
    uint64_t none_max = 0, all_min = UINT64_MAX, all_max = 0;
    size_t blocks = 0, freed = 0;
    for (uint32_t i = 0; i < LK_TIME_ROUNDS; i++) {
        blocks = lua_heap_fill_for_test(16, LK_TIME_OWNER);
        irq_flags_t flags = irq_save();
        uint64_t t0 = timer_get_count();
        (void)lua_heap_free_owner(LK_TIME_OWNER + 1u);  /* walk only */
        uint64_t t1 = timer_get_count();
        freed = lua_heap_free_owner(LK_TIME_OWNER);
        uint64_t t2 = timer_get_count();
        irq_restore(flags);
        none_max = t1 - t0 > none_max ? t1 - t0 : none_max;
        all_min = t2 - t1 < all_min ? t2 - t1 : all_min;
        all_max = t2 - t1 > all_max ? t2 - t1 : all_max;
        TEST_ASSERT_TRUE_MESSAGE(freed == blocks, "a tagged block was not freed");
        TEST_ASSERT_TRUE_MESSAGE(lua_heap_used_for_test() == used0,
                                 "heap use did not return to the start value");
    }
    uint32_t min_us = (uint32_t)(all_min * 1000000u / freq);
    uart_printf("  lua-kill release_time: blocks=%u walk_max_us=%u "
                "free_min_us=%u free_max_us=%u (IRQs masked)\n",
                (uint32_t)blocks, (uint32_t)(none_max * 1000000u / freq),
                min_us, (uint32_t)(all_max * 1000000u / freq));
    TEST_ASSERT_TRUE_MESSAGE(blocks > 20000u || used0 != 0, "the heap was not filled");
    /* The best round: the host can stop a QEMU CPU in any one of them. */
    TEST_ASSERT_TRUE_MESSAGE(min_us < LK_TIME_MAX_US, "the release took a tick");
}

/* ---------- Out of Lua memory at every allocation (#1696) ---------- */

/*
 * A Lua error outside a protected call ends the calling task: the panic
 * function, then abort(), which is task_exit(). So each operation runs in a
 * child task, once for each allocation it makes, with allocation n and all later
 * ones (or only n and the retry after Lua's emergency collection) failing.
 * The child must live, hold no shell lock and leave no slot, count or heap
 * block behind; the operation must work once n is past its last allocation.
 */

#define OOM_ALL     UINT32_MAX
#define OOM_WAIT_S  60

enum oom_op {
    OOM_NEWSTATE,
    OOM_NEWSTATE_ADMIN,
    OOM_LUA_E,
    OOM_LUA_REPL,
    OOM_LUA_ADMIN_ARGS,
    OOM_ERROR_NUMBER,
    OOM_ERROR_IN_CLOSE,
};

/* Written by the child, read by the test once the child is done or gone. */
static struct {
    volatile bool armed;
    volatile uint32_t pass;     /* allocations to let pass */
    volatile uint32_t fails;    /* then this many fail */
    volatile uint32_t fired;    /* failures in this round */
    enum oom_op op;
    uint32_t n;                 /* round: allocation n fails */
    uint32_t failed_ops;        /* rounds in which the operation failed */
    uint32_t leaks;             /* rounds after which something was held */
    uint32_t locks;             /* rounds after which the shell lock was held */
    int last_rc;                /* of the rounds without a failure */
    volatile bool done;
    struct task *task;
    struct shell_session *sess;
    size_t rx;
    size_t out_len;
    char out[200];              /* start of the round's shell output */
} oom;

extern shell_cmd_t external_commands[];
extern int num_external_commands;

static bool oom_fail_hook(void)
{
    if (!oom.armed || task_current() != oom.task) {
        return false;
    }
    if (oom.pass != 0) {
        oom.pass--;
        return false;
    }
    if (oom.fails == 0) {
        return false;
    }
    if (oom.fails != OOM_ALL) {
        oom.fails--;
    }
    oom.fired++;
    return true;
}

static int oom_read_char(struct shell_io *io)
{
    (void)io;
    static const char in[] = "exit\n";      /* leaves the REPL */
    return in[oom.rx++ % (sizeof(in) - 1u)];
}

static void oom_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && oom.out_len + 1u < sizeof(oom.out); i++) {
        oom.out[oom.out_len++] = buf[i];
        oom.out[oom.out_len] = '\0';
    }
}

static void oom_no_op(struct shell_io *io)
{
    (void)io;
}

static bool oom_is_open(struct shell_io *io)
{
    (void)io;
    return true;
}

/* A to-be-closed variable whose handler overflows the stack while a stack
 * overflow is being handled. Many locals: few frames fill the stack. */
static const char oom_close_script[] =
    "local function r()\n"
    "  local a,b,c,d,e,f,g,h,i,j,k,l,m,n,o,p,q,s,t,u,v,w,x,y,z\n"
    "  local A,B,C,D,E,F,G,H,I,J,K,L,M,N,O,P,Q,R,S,T,U,V,W,X,Y,Z\n"
    "  return 1 + r()\n"
    "end\n"
    "local x <close> = setmetatable({}, { __close = r })\n"
    "r()";

static int oom_run_op(lua_State *L)
{
    switch (oom.op) {
    case OOM_NEWSTATE:
    case OOM_NEWSTATE_ADMIN: {
        lua_State *N = oom.op == OOM_NEWSTATE ? lua_slm_newstate()
                                              : lua_slm_newstate_admin();
        if (!N) {
            return -1;
        }
        lua_slm_close(N);
        return 0;
    }
    case OOM_LUA_E:
        return shell_execute("lua -e \"x = 1\"");
    case OOM_LUA_REPL:
        return shell_execute("lua");
    case OOM_LUA_ADMIN_ARGS:
        /* No such file, so the first argument runs as code. */
        return shell_execute("lua-admin \"assert(arg[1] == 'a' and arg[2] == 'b')\" a b");
    case OOM_ERROR_NUMBER:
        return lua_slm_dostring(L, "error(42)") != 0 ? 0 : -1;
    case OOM_ERROR_IN_CLOSE:
        return lua_slm_dostring(L, oom_close_script) != 0 ? 0 : -1;
    }
    return -1;
}

/* One round; false when allocation n was never reached. */
static bool oom_round(uint32_t fails)
{
    const bool own_state = oom.op == OOM_ERROR_NUMBER ||
                           oom.op == OOM_ERROR_IN_CLOSE;
    struct lua_slm_usage before, after;
    lua_slm_usage_for_test(&before);
    lua_State *L = own_state ? lua_slm_newstate() : NULL;

    oom.out_len = 0;
    oom.out[0] = '\0';
    oom.rx = 0;
    oom.fired = 0;
    oom.pass = oom.n - 1u;
    oom.fails = fails;
    oom.armed = true;
    int rc = own_state && !L ? -1 : oom_run_op(L);
    oom.armed = false;

    const bool held = shell_mutation_pause();   /* and not taken back */
    oom.locks += held ? 1u : 0u;
    lua_slm_close(L);
    if (oom.sess->lua) {        /* `lua` keeps the session's state */
        lua_slm_close((lua_State *)oom.sess->lua);
        oom.sess->lua = NULL;
    }
    lua_slm_usage_for_test(&after);
    oom.leaks += lk_same(&before, &after) ? 0u : 1u;
    if (oom.fired == 0) {
        oom.last_rc |= rc;
        return false;
    }
    oom.failed_ops += rc != 0 ? 1u : 0u;
    return true;
}

static void oom_child(void *arg)
{
    (void)arg;
    static const uint32_t modes[] = { OOM_ALL, 2u };
    uint32_t first = 1;
    if (oom.op == OOM_ERROR_IN_CLOSE) {
        /* Slow rounds, and what is tested is the last allocations. */
        oom.n = OOM_ALL;
        (void)oom_round(OOM_ALL);
        uint32_t allocs = OOM_ALL - 1u - oom.pass;
        first = allocs > 32u ? allocs - 32u : 1u;
    }
    for (uint32_t m = 0; m < 2u; m++) {
        for (oom.n = first; oom_round(modes[m]); oom.n++) {
        }
    }
    __atomic_store_n(&oom.done, true, __ATOMIC_RELEASE);
}

static bool oom_child_over(void *ctx)
{
    return __atomic_load_n(&oom.done, __ATOMIC_ACQUIRE) || lk_has_ended(ctx);
}

static void oom_lock_probe(void *arg)
{
    shell_mutation_unlock(shell_mutation_lock());
    __atomic_store_n((volatile bool *)arg, true, __ATOMIC_RELEASE);
}

static void oom_sweep(const char *name, enum oom_op op, uint32_t min_failed)
{
    static volatile bool lock_free;
    /* A filtered run can get here before the shell task registered them. */
    bool have_lua = false;
    for (int i = 0; i < num_external_commands; i++) {
        have_lua |= strcmp(external_commands[i].name, "lua-admin") == 0;
    }
    if (!have_lua) {
        lua_shell_init();
    }
    struct lk_usage base;
    lk_begin(&base);
    struct shell_session *s = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(s);
    struct shell_io io = {
        .read_char = oom_read_char,
        .try_read_char = oom_read_char,
        .write = oom_write,
        .flush = oom_no_op,
        .close = oom_no_op,
        .is_open = oom_is_open,
    };
    s->io = &io;
    memset(&oom, 0, sizeof(oom));
    oom.op = op;
    oom.sess = s;
    oom.task = task_create("lua-oom", oom_child, NULL);
    struct lk_wait w = { 0 };
    if (oom.task) {
        w.id = oom.task->id;
        shell_session_bind(oom.task, s);
        lua_slm_alloc_fail_for_test = oom_fail_hook;
        scheduler_add_task(oom.task);
        (void)test_wait_until(name, oom_child_over, &w, TEST_WAIT_S(OOM_WAIT_S));
    }
    lua_slm_alloc_fail_for_test = NULL;
    const bool done = __atomic_load_n(&oom.done, __ATOMIC_ACQUIRE);

    lock_free = false;
    struct task *probe = task_create("lua-oom-lock", oom_lock_probe,
                                     (void *)&lock_free);
    if (probe) {
        scheduler_add_task(probe);
        (void)test_wait_flag("shell lock free", &lock_free, TEST_WAIT_S(2));
    }

    uart_printf("  lua-oom %s: done=%d n=%u failed=%u leaks=%u locks=%u "
                "rc=%d lock_free=%d\n", name, done, oom.n, oom.failed_ops,
                oom.leaks, oom.locks, oom.last_rc, lock_free);
    if (!done) {
        uart_printf("  lua-oom %s: last output: %s\n", name, oom.out);
    }
    (void)test_wait_until(name, lk_has_ended, &w, TEST_WAIT_S(2));
    s->io = NULL;
    shell_session_free(s);
    TEST_ASSERT_TRUE_MESSAGE(done, "a failed Lua allocation ended the task (#1696)");
    TEST_ASSERT_TRUE_MESSAGE(lock_free, "the shell lock stayed held (#1696)");
    TEST_ASSERT_EQUAL_UINT(0, oom.locks);
    TEST_ASSERT_EQUAL_UINT(0, oom.leaks);
    TEST_ASSERT_EQUAL_INT(0, oom.last_rc);
    TEST_ASSERT_TRUE_MESSAGE(oom.failed_ops >= min_failed,
                             "the injected failures did not reach the operation");
    lk_end(name, 1, 0, 0, &base);
}

static void test_lua_oom_newstate(void)
{
    oom_sweep("oom_newstate", OOM_NEWSTATE, 100);
}

static void test_lua_oom_newstate_admin(void)
{
    oom_sweep("oom_newstate_admin", OOM_NEWSTATE_ADMIN, 100);
}

static void test_lua_oom_lua_command(void)
{
    oom_sweep("oom_lua_e", OOM_LUA_E, 100);
}

static void test_lua_oom_lua_repl(void)
{
    oom_sweep("oom_lua_repl", OOM_LUA_REPL, 100);
}

static void test_lua_oom_lua_admin_command(void)
{
    oom_sweep("oom_lua_admin", OOM_LUA_ADMIN_ARGS, 100);
}

/* The script fails in every round, so only the task's life is checked. */
static void test_lua_oom_error_number(void)
{
    oom_sweep("oom_error_number", OOM_ERROR_NUMBER, 0);
}

static void test_lua_oom_error_in_close(void)
{
    oom_sweep("oom_error_in_close", OOM_ERROR_IN_CLOSE, 0);
}

/* A Lua task whose state cannot be set up ends and gives everything back. */
static volatile uint32_t oom_task_pass;
static struct task *oom_not_task;

static bool oom_task_hook(void)
{
    if (task_current() == oom_not_task) {
        return false;
    }
    if (oom_task_pass != 0) {
        oom_task_pass--;
        return false;
    }
    return true;
}

static void test_lua_oom_task_state(void)
{
    struct lk_usage base;
    lk_begin(&base);
    uint32_t bad_setup = 0;
    oom_not_task = task_current();
    for (uint32_t i = 0; i < 12u; i++) {
        oom_task_pass = i * 20u;
        lua_slm_alloc_fail_for_test = oom_task_hook;
        struct lk_wait w = { 0 };
        w.id = lk_spawn("tid = slm.task_create('lk_oom', function() end)");
        if (w.id == 0 ||
            test_wait_until("oom_task", lk_has_ended, &w, TEST_WAIT_S(5)) < 0) {
            bad_setup++;
        }
        lua_slm_alloc_fail_for_test = NULL;
    }
    lk_end("oom_task_state", 12, bad_setup, 0, &base);
}

/* ---------- Message callbacks that dispatch again (#1697) ---------- */

/*
 * slm.yield, sleep, msg_drain, read_line and try_getc run pending message
 * callbacks. A callback that uses one of them must not get its own message
 * again, nor another callback inside it. Each callback below stops nesting
 * after a few levels: without the fix it would overflow the task's stack
 * before Lua's own limit, and take the kernel down instead of failing.
 */

/* `nest(f)`: call f unless callbacks are already 10 deep. */
#define CB_NEST                                                            \
    "depth = 0\n"                                                          \
    "function nest(f)\n"                                                   \
    "  if depth < 10 then depth = depth + 1 f() depth = depth - 1 end\n"   \
    "end\n"

/* `ways`: each function that dispatches, by name. read_line and try_getc read
 * from the session cb_begin() binds. */
#define CB_WAYS                                                            \
    CB_NEST                                                                \
    "ways = {\n"                                                         \
    "  { 'yield', slm.yield },\n"                                          \
    "  { 'sleep', function() slm.sleep(1) end },\n"                        \
    "  { 'msg_drain', slm.msg_drain },\n"                                  \
    "  { 'read_line', slm.read_line },\n"                                  \
    "  { 'try_getc', slm.try_getc },\n"                                    \
    "}\n"

static struct shell_io cb_io = {
    .read_char = oom_read_char,
    .try_read_char = oom_read_char,
    .write = oom_write,
    .flush = oom_no_op,
    .close = oom_no_op,
    .is_open = oom_is_open,
};
static struct shell_session *cb_sess;
static struct shell_session *cb_old_sess;

static void cb_begin(struct lk_usage *base)
{
    lk_begin(base);
    memset(&oom, 0, sizeof(oom));
    cb_old_sess = shell_session_current();
    cb_sess = shell_session_alloc();
    TEST_ASSERT_NOT_NULL(cb_sess);
    cb_sess->io = &cb_io;
    shell_session_bind(task_current(), cb_sess);
}

static void cb_unbind(void)
{
    if (cb_sess) {
        shell_session_bind(task_current(), cb_old_sess);
        cb_sess->io = NULL;
        shell_session_free(cb_sess);
        cb_sess = NULL;
    }
}

static bool cb_run(const char *name, const char *code)
{
    const bool ok = luaL_dostring(lk_L, code) == LUA_OK;
    if (!ok) {
        const char *msg = lua_tostring(lk_L, -1);
        uart_printf("  lua-callback %s: %s\n", name, msg ? msg : "(no text)");
    }
    lua_settop(lk_L, 0);
    return ok;
}

static int cb_global(const char *name)
{
    lua_getglobal(lk_L, name);
    int n = (int)lua_tointeger(lk_L, -1);
    lua_pop(lk_L, 1);
    return n;
}

/* Every way to dispatch, inside a callback run by every way. */
static void test_lua_callback_one_call(void)
{
    struct lk_usage base;
    cb_begin(&base);
    const bool ok = cb_run("one_call", CB_WAYS
        "local bad, inner = '', nil\n"
        "assert(slm.msg_subscribe('/cb/one', function(t, d)\n"
        "  calls = calls + 1\n"
        "  assert(t == '/cb/one' and d == 'm')\n"
        "  nest(inner)\n"
        "  ended = ended + 1\n"
        "end))\n"
        "for o = 1, #ways do\n"
        "  for i = 1, #ways do\n"
        "    calls, ended, inner = 0, 0, ways[i][2]\n"
        "    assert(slm.msg_publish('/cb/one', 'm') == 1)\n"
        "    ways[o][2]()\n"
        "    local first = calls\n"
        "    ways[o][2]()\n"
        "    if first ~= 1 or calls ~= 1 or ended ~= 1 then\n"
        "      bad = bad .. ' ' .. ways[o][1] .. '/' .. ways[i][1] .. '=' .. calls\n"
        "    end\n"
        "  end\n"
        "end\n"
        "assert(bad == '', 'calls for one message:' .. bad)");
    cb_unbind();
    lk_end("callback_one_call", 0, 0, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(ok, "not one call for one message (#1697)");
}

/* Several messages are waiting and each callback dispatches: every callback
 * ends before the next starts, highest priority first. */
static void test_lua_callback_order(void)
{
    struct lk_usage base;
    cb_begin(&base);
    const bool ok = cb_run("order", CB_WAYS
        "local log, inner, own\n"
        "local function sub(topic, name)\n"
        "  assert(slm.msg_subscribe(topic, function(_, d)\n"
        "    log = log .. name .. d .. '<'\n"
        "    if name == 'b' then own = slm.msg_publish(topic, 'again') end\n"
        "    if name == 'c' then slm.msg_publish('/cb/d', '5') end\n"
        "    nest(inner)\n"
        "    log = log .. '>'\n"
        "  end))\n"
        "end\n"
        "sub('/cb/a', 'a') sub('/cb/a', 'A') sub('/cb/b', 'b')\n"
        "sub('/cb/c', 'c') sub('/cb/w/*', 'w') sub('/cb/d', 'd')\n"
        "for i = 1, #ways do\n"
        "  log, inner, own = '', ways[i][2], nil\n"
        "  assert(slm.msg_publish('/cb/a', '1') == 1)\n"
        "  assert(slm.msg_publish_priority('/cb/b', '2', 5) == 1)\n"
        "  assert(slm.msg_publish_priority('/cb/c', '3', 9) == 1)\n"
        "  assert(slm.msg_publish_priority('/cb/w/x', '4', 2) == 1)\n"
        "  slm.msg_drain()\n"
        "  slm.msg_drain()\n"
        "  assert(log == 'c3<>b2<>w4<>a1<>A1<>d5<>', ways[i][1] .. ': ' .. log)\n"
        "  assert(own == 0, 'a callback refilled its own mailbox')\n"
        "end");
    cb_unbind();
    lk_end("callback_order", 0, 0, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(ok, "callbacks nested, or a message was lost or "
                                 "delivered twice (#1697)");
}

/* A callback that raises after dispatching: later messages still arrive. */
static void test_lua_callback_error(void)
{
    struct lk_usage base;
    cb_begin(&base);
    const bool ok = cb_run("error", CB_WAYS
        "local errs = { 'text', 42, {}, false }\n"
        "local calls, good, inner, err = 0, 0, nil, nil\n"
        "assert(slm.msg_subscribe('/cb/err', function()\n"
        "  calls = calls + 1\n"
        "  nest(inner)\n"
        "  error(err)\n"
        "end))\n"
        "assert(slm.msg_subscribe('/cb/err', function() good = good + 1 end))\n"
        "for i = 1, #ways do\n"
        "  for e = 1, #errs do\n"
        "    calls, good, inner, err = 0, 0, ways[i][2], errs[e]\n"
        "    for n = 1, 3 do\n"
        "      assert(slm.msg_publish('/cb/err', 'm') == 1)\n"
        "      slm.yield()\n"
        "      assert(calls == n and good == n,\n"
        "             ways[i][1] .. ' error ' .. e .. ' message ' .. n ..\n"
        "             ': calls ' .. calls .. ' ' .. good)\n"
        "    end\n"
        "  end\n"
        "end");
    cb_unbind();
    lk_end("callback_error", 0, 0, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(ok, "messages stopped or repeated after a "
                                 "callback error (#1697)");
}

/* slm.sleep in a callback takes its time, slm.yield lets a task run. */
static volatile uint32_t cb_peer_runs;
static volatile bool cb_peer_stop;

static void cb_peer(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&cb_peer_stop, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&cb_peer_runs, 1u, __ATOMIC_RELAXED);
        yield();
    }
}

static int cb_l_peer_runs(lua_State *L)
{
    lua_pushinteger(L, (lua_Integer)__atomic_load_n(&cb_peer_runs, __ATOMIC_RELAXED));
    return 1;
}

static void test_lua_callback_sleep_yield(void)
{
    struct lk_usage base;
    cb_begin(&base);
    cb_peer_runs = 0;
    __atomic_store_n(&cb_peer_stop, false, __ATOMIC_RELEASE);
    /* On this CPU, so it runs only when this task gives the CPU up. */
    struct task *peer = task_create("lua-cb-peer", cb_peer, NULL);
    struct lk_wait w = { 0 };
    if (peer) {
        w.id = peer->id;
        task_set_affinity(peer, task_current()->assigned_cpu);
        scheduler_add_task(peer);
    }
    lua_pushcfunction(lk_L, cb_l_peer_runs);
    lua_setglobal(lk_L, "peer_runs");
    const bool ok = peer && cb_run("sleep_yield", CB_NEST
        "us, runs = 0, 0\n"
        "assert(slm.msg_subscribe('/cb/time', function()\n"
        "  nest(function()\n"
        "    local r = peer_runs()\n"
        "    for i = 1, 100 do slm.yield() end\n"
        "    runs = peer_runs() - r\n"
        "    local t = slm.uptime_us()\n"
        "    slm.sleep(50)\n"
        "    us = slm.uptime_us() - t\n"
        "  end)\n"
        "end))\n"
        "assert(slm.msg_publish('/cb/time', 'm') == 1)\n"
        "slm.msg_drain()");
    const int us = cb_global("us"), runs = cb_global("runs");
    __atomic_store_n(&cb_peer_stop, true, __ATOMIC_RELEASE);
    const bool peer_over = lk_wait_end("lua-cb-peer", w.id);
    uart_printf("  lua-callback sleep_yield: sleep(50)=%d us, other task's "
                "turns in 100 yields=%d\n", us, runs);
    cb_unbind();
    lk_end("callback_sleep_yield", 1, peer_over ? 0u : 1u, 0, &base);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE_MESSAGE(us >= 50000, "slm.sleep in a callback was short");
    TEST_ASSERT_TRUE_MESSAGE(runs > 10, "slm.yield in a callback did not yield");
}

/* A publisher on another task is ready to refill the mailbox as soon as it is
 * free: the second callback of a message must still see that message. */
static void test_lua_callback_data_stable(void)
{
    struct lk_usage base;
    cb_begin(&base);
    bool ok = cb_run("data_stable", CB_NEST
        "n1, n2, order, differ = 0, 0, 0, 0\n"
        "local open = {}\n"
        "local function num(d) return tonumber(d:sub(1, 2)) end\n"
        "assert(slm.msg_subscribe('/cb/data', function(_, d)\n"
        "  n1 = n1 + 1\n"
        "  if num(d) ~= n1 then order = order + 1 end\n"
        "  open[#open + 1] = d\n"
        "  nest(function() slm.sleep(2) end)\n"
        "end))\n"
        "assert(slm.msg_subscribe('/cb/data', function(_, d)\n"
        "  n2 = n2 + 1\n"
        "  if d ~= table.remove(open) then differ = differ + 1 end\n"
        "end))");
    struct lk_wait w = { 0 };
    w.id = lk_spawn("tid = slm.task_create('lk_pub', function()\n"
                    "  for i = 10, 29 do\n"
                    "    local d = string.format('%02d', i - 9) .. string.rep('x', 10 * i)\n"
                    "    assert(slm.msg_publish('/cb/data', d) == 1)\n"
                    "  end\n"
                    "end)");
    ok = ok && w.id != 0 &&
         test_wait_until("lk_pub", lk_drained_and_ended, &w, TEST_WAIT_S(10)) >= 0 &&
         lk_wait_end("lk_pub", w.id);
    const int n1 = cb_global("n1"), n2 = cb_global("n2");
    const int order = cb_global("order"), differ = cb_global("differ");
    uart_printf("  lua-callback data_stable: messages=20 first=%d second=%d "
                "out_of_order=%d changed_between_callbacks=%d\n",
                n1, n2, order, differ);
    cb_unbind();
    lk_end("callback_data_stable", 1, 0, 0, &base);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_INT(0, differ);
    TEST_ASSERT_EQUAL_INT(0, order);
    TEST_ASSERT_EQUAL_INT(20, n1);
    TEST_ASSERT_EQUAL_INT(20, n2);
}

/* Killed while a callback sleeps. Other states get their messages meanwhile,
 * and so does the next state in the killed one's slot. */
static void test_lua_callback_kill(void)
{
    struct lk_usage base;
    cb_begin(&base);
    uint32_t bad_setup = 0, bad_kill = 0;
    bool ok = cb_run("kill", "got = 0\n"
        "assert(slm.msg_subscribe('/cb/main', function() got = got + 1 end))");
    struct lk_wait w = { .id = 0, .subs = lk_subs() + 1u };
    w.id = lk_spawn("tid = slm.task_create('lk_cb', function()\n"
                    CB_NEST
                    "  slm.msg_subscribe('/cb/kill', function()\n"
                    "    nest(function() slm.sleep(600000) end)\n"
                    "  end)\n"
                    "  slm.msg_publish('/cb/kill', 'm')\n"
                    "  slm.yield()\n"
                    "end)");
    if (w.id == 0 ||
        test_wait_until("lk_cb", lk_is_sleeping, &w, TEST_WAIT_S(2)) < 0) {
        bad_setup++;
    }
    ok = ok && cb_run("kill", "assert(slm.msg_publish('/cb/main', 'm') == 1)\n"
                              "slm.yield()");
    const int while_asleep = cb_global("got");
    if (w.id == 0 || !lk_lua_kill(w.id)) {
        bad_kill++;
    }
    w.id = lk_spawn("tid = slm.task_create('lk_cb2', function()\n"
                    "  local n = 0\n"
                    "  slm.msg_subscribe('/cb/kill', function() n = n + 1 end)\n"
                    "  slm.msg_publish('/cb/kill', 'm')\n"
                    "  slm.yield()\n"
                    "  if n == 1 then slm.msg_publish('/cb/main', 'm') end\n"
                    "end)");
    if (w.id == 0 ||
        test_wait_until("lk_cb2", lk_drained_and_ended, &w, TEST_WAIT_S(2)) < 0 ||
        !lk_wait_end("lk_cb2", w.id)) {
        bad_setup++;
    }
    ok = ok && cb_run("kill", "slm.yield()");
    const int next_state = cb_global("got") - while_asleep;
    uart_printf("  lua-callback kill: other state got %d, next state in the "
                "slot got %d\n", while_asleep, next_state);
    cb_unbind();
    lk_end("callback_kill", 2, bad_setup, bad_kill, &base);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE_MESSAGE(while_asleep == 1,
                             "a sleeping callback stopped another state's messages");
    TEST_ASSERT_TRUE_MESSAGE(next_state == 1,
                             "a killed callback stopped the next state's messages");
}

/* Out of memory at every allocation of a dispatch: a callback that cannot be
 * called misses the message, none gets it twice, and later ones arrive. */
static void test_lua_callback_oom(void)
{
    struct lk_usage base;
    cb_begin(&base);
    static const uint32_t modes[] = { OOM_ALL, 2u };
    uint32_t rounds = 0, twice = 0, raised = 0, stopped = 0, missed = 0;
    /* Every call allocates its payload: too long to be interned, and the
     * collection empties lua_pushstring()'s cache. So does the text of a
     * number that is raised as the error. */
    bool ok = cb_run("oom",
        "c1, c2, c3, seq = 0, 0, 0, 1000\n"
        "local function sub(f) assert(slm.msg_subscribe('/cb/oom', f)) end\n"
        "sub(function(_, d) c1 = c1 + 1 d = nil collectgarbage() end)\n"
        "sub(function(_, d) c2 = c2 + 1 d = nil collectgarbage() error(seq) end)\n"
        "sub(function() c3 = c3 + 1 end)\n"
        "function publish()\n"
        "  c1, c2, c3, seq = 0, 0, 0, seq + 1\n"
        "  assert(slm.msg_publish('/cb/oom', seq .. string.rep('y', 60)) == 1)\n"
        "end\n"
        "drain = slm.msg_drain\n");
    oom.task = task_current();
    for (uint32_t m = 0; ok && m < 2u; m++) {
        for (oom.n = 1;; oom.n++) {
            lua_getglobal(lk_L, "publish");
            ok = lua_pcall(lk_L, 0, 0, 0) == LUA_OK;
            lua_getglobal(lk_L, "drain");
            oom.fired = 0;
            oom.pass = oom.n - 1u;
            oom.fails = modes[m];
            oom.armed = true;
            lua_slm_alloc_fail_for_test = oom_fail_hook;
            const int rc = ok ? lua_pcall(lk_L, 0, 0, 0) : LUA_OK;
            lua_slm_alloc_fail_for_test = NULL;
            oom.armed = false;
            raised += rc != LUA_OK ? 1u : 0u;
            lua_settop(lk_L, 0);
            ok = ok && cb_run("oom", "slm.msg_drain()");
            const int c1 = cb_global("c1"), c2 = cb_global("c2"), c3 = cb_global("c3");
            twice += c1 > 1 || c2 > 1 || c3 > 1 ? 1u : 0u;
            missed += c1 == 0 || c2 == 0 || c3 == 0 ? 1u : 0u;
            ok = ok && cb_run("oom", "publish() slm.msg_drain()");
            stopped += cb_global("c1") == 1 && cb_global("c2") == 1 &&
                       cb_global("c3") == 1 ? 0u : 1u;
            if (!ok || oom.fired == 0 || oom.n > 1000u) {
                break;
            }
            rounds++;
        }
    }
    uart_printf("  lua-callback oom: rounds=%u raised=%u twice=%u missed=%u "
                "stopped=%u\n", rounds, raised, twice, missed, stopped);
    cb_unbind();
    lk_end("callback_oom", 0, 0, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(stopped == 0, "messages stopped after an allocation "
                                           "failed in a dispatch (#1697)");
    TEST_ASSERT_TRUE_MESSAGE(twice == 0, "a message was delivered twice after an "
                                         "allocation failed (#1697)");
    TEST_ASSERT_TRUE_MESSAGE(raised == 0, "the dispatch raised an error");
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE_MESSAGE(rounds >= 6u, "no allocation was made to fail");
}

/* ---------- Remote client gone while a command runs (#1695) ---------- */

/*
 * A remote session's task must end once its client is gone, whatever Lua
 * script or full-screen command it runs. Each test below runs a command in
 * a task on CPU 0 (as the telnet and SSH session tasks are) with a fake
 * remote session, and closes the session once the script has printed "go".
 *
 * net_poll() is called by a task of its own, as net_pump does: at idle
 * priority, like the session's task, with a sleep between two polls. Test
 * kernels have no net_pump. A poll from the test task would hide a script
 * that net_pump never finds in the run queue: one that sleeps in C calls is
 * switched in by the tick that wakes it. For such scripts the pump polls only
 * while they all sleep, with time to go (sc_poll_asleep): around the tick that
 * wakes them it can find them in the queue after all.
 */
#define SC_WAIT_S     10u
#define SC_MAX_TASKS  5u
#define SC_LIMIT_MS   4000u             /* finalizers may take 2000 */

struct sc_run {
    const char *cmd;
    const char *input;                  /* read before "no data" */
    struct shell_io io;
    struct shell_session *sess;
    struct task *task;                  /* valid until `done` */
    uint64_t end_count;                 /* timer at `done` */
    struct lk_wait w;
    volatile bool closed;
    volatile bool close_with_input;     /* setting `input` closes it too */
    volatile bool done;
    volatile uint32_t in_pos;
    uint32_t out_len;
    char out[400];                      /* start of the output */
};

static struct sc_run sc_runs[SC_MAX_TASKS];
static uint32_t sc_cpu;                 /* where sc_start() pins the task */

static int sc_try_read_char(struct shell_io *io)
{
    struct sc_run *r = io->ctx;
    const char *in = __atomic_load_n(&r->input, __ATOMIC_ACQUIRE);
    if (in == NULL || in[r->in_pos] == '\0') {
        return -1;
    }
    return (unsigned char)in[r->in_pos++];
}

static int sc_read_char(struct shell_io *io)
{
    struct sc_run *r = io->ctx;
    for (;;) {
        int c = sc_try_read_char(io);
        if (c >= 0 || r->closed) {
            return c;
        }
        task_sleep_ms(1);
    }
}

static void sc_write(struct shell_io *io, const char *buf, size_t len)
{
    struct sc_run *r = io->ctx;
    for (size_t i = 0; i < len && r->out_len + 1u < sizeof(r->out); i++) {
        r->out[r->out_len + 1u] = '\0';
        r->out[r->out_len++] = buf[i];
    }
    /* print('z') and print({}): C calls that sleep. */
    if (len > 0 && (buf[0] == 'z' || (len > 5 && strncmp(buf, "table", 5) == 0))) {
        task_sleep_ms(300);
    }
}

static bool sc_is_open(struct shell_io *io)
{
    struct sc_run *r = io->ctx;
    return !r->closed &&
           !(r->close_with_input && __atomic_load_n(&r->input, __ATOMIC_ACQUIRE));
}

static volatile bool sc_pump_on;
static volatile bool sc_pump_ended;
static volatile bool sc_poll_asleep;

/* Whether every script sleeps for 20 ms more at least. wake_time_ns is a
 * counter value, and 0 for a task that does not sleep. */
static bool sc_all_asleep(void)
{
    const uint64_t soon = timer_get_count() + timer_get_frequency() / 50u;
    for (uint32_t i = 0; i < SC_MAX_TASKS; i++) {
        const struct sc_run *r = &sc_runs[i];
        if (r->task && !__atomic_load_n(&r->done, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&r->task->wake_time_ns, __ATOMIC_ACQUIRE) < soon) {
            return false;
        }
    }
    return true;
}

static void sc_pump(void *arg)
{
    (void)arg;
    while (sc_pump_on) {
        if (!sc_poll_asleep || sc_all_asleep()) {
            net_poll();
        }
        task_sleep_ms(10);
    }
    __atomic_store_n(&sc_pump_ended, true, __ATOMIC_RELEASE);
}

static void sc_pump_start(void)
{
    if (sc_pump_on) {
        return;
    }
    struct task *t = task_create_with_priority("lua-pump", sc_pump, NULL,
                                               TASK_PRIORITY_IDLE);
    TEST_ASSERT_NOT_NULL(t);
    sc_pump_on = true;
    sc_pump_ended = false;
    task_set_affinity(t, 0);
    scheduler_add_task(t);
}

static void sc_pump_stop(void)
{
    if (sc_pump_on) {
        sc_pump_on = false;
        for (int i = 0; i < 200 && !sc_pump_ended; i++) {
            task_sleep_ms(10);
        }
    }
}

/* Ends like a session's task: frees the session, and with it the REPL's
 * state. */
static void sc_task(void *arg)
{
    struct sc_run *r = arg;
    (void)shell_execute(r->cmd);
    struct shell_session *s = r->sess;
    r->sess = NULL;
    shell_session_unbind(task_current());
    shell_session_free(s);
    r->end_count = timer_get_count();
    __atomic_store_n(&r->done, true, __ATOMIC_RELEASE);
}

/* The conditions sleep: the test task's yield() would leave CPU 0 to nobody
 * at idle priority. */
static bool sc_has_started(void *ctx)
{
    struct sc_run *r = ctx;
    task_sleep_ms(5);
    return strstr(r->out, "go") != NULL || strstr(r->out, "\033[2J") != NULL ||
           r->done;                     /* a script, or top's first frame */
}

static bool sc_is_done(void *ctx)
{
    task_sleep_ms(5);
    return __atomic_load_n(&((struct sc_run *)ctx)->done, __ATOMIC_ACQUIRE);
}

static bool sc_task_has_ended(void *ctx)
{
    task_sleep_ms(5);
    return lk_has_ended(ctx);
}

static bool sc_start(struct sc_run *r, const char *cmd, const char *input)
{
    memset(r, 0, sizeof(*r));
    r->cmd = cmd;
    r->input = input;
    r->io = (struct shell_io){
        .read_char = sc_read_char,
        .try_read_char = sc_try_read_char,
        .write = sc_write,
        .flush = oom_no_op,
        .close = oom_no_op,
        .is_open = sc_is_open,
        .ctx = r,
    };
    r->sess = shell_session_alloc();
    if (!r->sess) {
        return false;
    }
    r->sess->io = &r->io;
    struct task *t = task_create_with_priority("lua-closed", sc_task, r,
                                               TASK_PRIORITY_IDLE);
    if (!t) {
        return false;
    }
    r->w.id = t->id;
    task_set_affinity(t, sc_cpu);
    shell_session_bind(t, r->sess);
    r->task = t;
    scheduler_add_task(t);
    return test_wait_until("script start", sc_has_started, r,
                           TEST_WAIT_S(SC_WAIT_S)) >= 0 && !r->done;
}

/* Wait for the end; a task that does not end is killed, so that the tests
 * after this one can run. Returns whether it ended by itself. */
static bool sc_finish(struct sc_run *r)
{
    bool ended = false;
    if (r->w.id != 0) {
        ended = test_wait_until("session end", sc_is_done, r,
                                TEST_WAIT_S(SC_WAIT_S)) >= 0;
        r->task = NULL;
        if (!ended) {
            (void)lk_shell_kill(r->w.id);
        }
        (void)test_wait_until("session task end", sc_task_has_ended, &r->w,
                              TEST_WAIT_S(2));
    }
    if (r->sess) {
        shell_session_free(r->sess);    /* closes the REPL's state too */
        r->sess = NULL;
    }
    return ended;
}

static bool sc_has_command(void *name)
{
    for (int i = 0; i < num_external_commands; i++) {
        if (strcmp(external_commands[i].name, name) == 0) {
            return true;
        }
    }
    return false;
}

static void sc_setup(void)
{
    sc_pump_start();
#if !defined(PLATFORM_X86_64)
    /* A filtered run can get here before the shell task, whose shell_init()
     * empties the table first: wait for `ktest`, which it registers after the
     * Lua commands. Sleep, because yield() does not let that task run: its
     * priority is lower. On x86-64 the harness has registered them. */
    for (uint32_t i = 0; i < 200u && !sc_has_command("ktest"); i++) {
        task_sleep_ms(10);
    }
    TEST_ASSERT_TRUE_MESSAGE(sc_has_command("ktest"), "no shell task");
#endif
    if (!sc_has_command("lua-admin")) {
        lua_shell_init();
    }
}

/*
 * Every kind of command ends after the close, and gives everything back.
 *
 * The cases of a group run at the same time and are closed together, because
 * most of them take the second that a script gets to clean up. A group has
 * at most SC_MAX_TASKS cases, and one lua-admin: that holds the shell lock
 * until it ends. A script that sleeps must not share CPU 0 with one that
 * does not: it would wait in the run queue behind it, where net_poll() finds
 * it even without the call and return hook.
 */
static void test_session_closed_scripts(void)
{
    static const struct {
        char group;                     /* 'S', 'T': sleep in C calls */
        const char *name;
        const char *cmd;
        const char *input;
    } cases[] = {
        { 'A', "repl_script", "lua",
                      "print('go') while true do end\nwhile true do end\n" },
        { 'A', "try_getc", "lua -e \"print('go') "
                      "while true do pcall(slm.try_getc) end\"", NULL },
        { 'A', "no_input", "lua -e \"print('go') while true do end\"", NULL },
        { 'A', "no_input_admin", "lua-admin -e \"print('go') "
                      "while true do end\"", NULL },
        { 'A', "callback", "lua -e \"slm.msg_subscribe('/sc/a', function() "
                      "print('go') while true do pcall(slm.try_getc) end end) "
                      "slm.msg_publish('/sc/a', 'm') "
                      "while true do slm.yield() end\"", NULL },

        { 'B', "callback_no_input", "lua -e \"slm.msg_subscribe('/sc/b', "
                      "function() print('go') while true do end end) "
                      "slm.msg_publish('/sc/b', 'm') "
                      "while true do pcall(slm.yield) end\"", NULL },
        { 'B', "nested_pcall", "lua -e \"local function f(n) while true do "
                      "if n > 0 then pcall(f, n - 1) else print('go') "
                      "while true do pcall(slm.try_getc) end end end end "
                      "f(10)\"", NULL },
        /* These two sleep only until the close: then the sleep returns at
         * once. */
        { 'B', "sleep_loop", "lua -e \"print('go') "
                      "while true do pcall(slm.sleep, 3600000) end\"", NULL },
        { 'B', "exec_sleep", "lua-admin -e \"print('go') while true do "
                      "pcall(slm.shell_exec, 'sleep 300') end\"", NULL },
        { 'B', "close_loop", "lua -e \"local t <close> = setmetatable({}, "
                      "{ __close = function() while true do end end }) "
                      "print('go') while true do end\"", NULL },

        /* A message handler that does not end. It must not get the hook's
         * error; and it must end when it runs for the script's own. */
        { 'C', "handler_loop", "lua -e \"xpcall(function() print('go') "
                      "while true do end end, "
                      "function() print('BAD') while true do end end)\"", NULL },
        { 'C', "handler_own_error", "lua -e \"N = 0 "
                      "xpcall(function() error('x') end, "
                      "function() N = N + 1 print(N > 1 and 'BAD' or 'go') "
                      "while true do end end)\"", NULL },
        /* A finalizer that does not end: in a collection, when the command
         * closes its state, and when the session closes the REPL's. */
        { 'C', "gc_loop", "lua -e \"setmetatable({}, { __gc = function() "
                      "print('go') while true do end end }) "
                      "collectgarbage()\"", NULL },
        { 'C', "gc_at_close", "lua -e \"X = setmetatable({}, { __gc = function() "
                      "print('go') while true do end end })\"", NULL },
        { 'C', "gc_at_repl_close", "lua", "X = setmetatable({}, "
                      "{ __gc = function() while true do end end }) "
                      "print('go')\n" },

        /* Finalizers whose number, or whose error handling, must not make the
         * end take longer than SC_LIMIT_MS (group 'D'). */
        { 'D', "gc_400", "lua -e \"X = {} for i = 1, 400 do "
                      "X[i] = setmetatable({}, { __gc = function() "
                      "while true do end end }) end print('go')\"", NULL },
        { 'D', "gc_pcall_loop", "lua -e \"X = setmetatable({}, "
                      "{ __gc = function() print('go') while true do "
                      "pcall(function() while true do end end) end end })\"",
                      NULL },
        { 'D', "gc_pcall_nested", "lua -e \"local function f(n) while true do "
                      "if n > 0 then pcall(f, n - 1) else print('go') "
                      "while true do end end end end "
                      "X = setmetatable({}, { __gc = function() f(40) end })\"",
                      NULL },
        /* print() of a table sleeps for 300 ms, and runs no Lua code where the
         * hook could raise. */
        { 'E', "gc_c_40", "lua -e \"X = {} for i = 1, 40 do "
                      "X[i] = setmetatable({}, { __gc = print }) "
                      "end print('go')\"", NULL },
        { 'F', "gc_makes_new", "lua -e \"T = {} function F() while true do "
                      "T[#T + 1] = setmetatable({}, { __gc = F }) end end "
                      "setmetatable({}, { __gc = F }) print('go') "
                      "collectgarbage()\"", NULL },

        /* Time spent in C calls that sleep and don't look at the session, and
         * in commands. */
        { 'S', "c_sleep", "lua -e \"print('go') while true do pcall(print, 'z') "
                      "end\"", NULL },
        { 'S', "gc_sleep", "lua -e \"setmetatable({}, { __gc = function() "
                      "print('go') while true do print('z') end "
                      "end }) collectgarbage()\"", NULL },
        { 'S', "exec_bench", "lua-admin -e \"print('go') while true do "
                      "pcall(slm.shell_exec, 'bench idle-wakes 300') end\"",
                      NULL },
        /* Alone: top's sleep_ms() yields in a loop on x86-64. */
        { 'T', "script_top", "lua-admin -e \"print('go') while true do "
                      "slm.shell_exec('top 60') end\"", NULL },

        /* These end without the second. */
        { 'Z', "repl", "lua", "print('go')\n" },
        { 'Z', "top", "top", NULL },
        { 'Z', "sleep", "lua -e \"print('go') slm.sleep(3600000)\"", NULL },
        { 'Z', "exec_long_sleep", "lua-admin -e \"print('go') "
                      "slm.shell_exec('sleep 3600000')\"", NULL },
    };
    const uint32_t count = sizeof(cases) / sizeof(cases[0]);
    sc_setup();
    struct lk_usage base;
    lk_begin(&base);
    uint32_t bad_start = 0;
    uint32_t stuck = 0;
    uint32_t handlers = 0;
    uint32_t late = 0;
    uint32_t n;                         /* cases in this group */
    for (uint32_t first = 0; first < count; first += n) {
        const char group = cases[first].group;
        bool started[SC_MAX_TASKS];
        for (n = 0; first + n < count && cases[first + n].group == group; n++) {
            TEST_ASSERT_TRUE_MESSAGE(n < SC_MAX_TASKS, "group too large");
            started[n] = sc_start(&sc_runs[n], cases[first + n].cmd,
                                  cases[first + n].input);
        }
#if defined(PLATFORM_X86_64)
        sc_poll_asleep = group == 'S';
#else
        sc_poll_asleep = group == 'S' || group == 'T';
#endif
        const uint64_t t0 = timer_get_count();
        for (uint32_t i = 0; i < n; i++) {
            sc_runs[i].closed = true;
        }
        for (uint32_t i = 0; i < n; i++) {
            struct sc_run *r = &sc_runs[i];
            const char *name = cases[first + i].name;
            const bool ended = sc_finish(r);
            const uint64_t end = ended ? r->end_count : timer_get_count();
            const uint32_t ms =
                (uint32_t)((end - t0) * 1000u / timer_get_frequency());
            late += group >= 'D' && group <= 'F' && ms > SC_LIMIT_MS ? 1u : 0u;
            bad_start += started[i] ? 0u : 1u;
            stuck += ended ? 0u : 1u;
            const bool handler_ran = strstr(r->out, "BAD") != NULL;
            handlers += handler_ran ? 1u : 0u;
            uart_printf("  session-closed %s: started=%d ended=%d after %u ms%s\n",
                        name, started[i], ended, ms,
                        handler_ran ? " handler ran" : "");
            if (!started[i]) {
                uart_printf("  session-closed %s: output: %s\n", name, r->out);
            }
        }
        sc_poll_asleep = false;
    }
    TEST_ASSERT_TRUE_MESSAGE(bad_start == 0, "a script did not start");
    TEST_ASSERT_TRUE_MESSAGE(stuck == 0, "a session task went on running after "
                                         "its client was gone (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(late == 0, "finalizers went on for longer than "
                                        "they may (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(handlers == 0, "the hook's error went to a message "
                                            "handler (#1695)");
    /* Also that lua-admin gave the shell lock back. */
    static volatile bool lock_free;
    lock_free = false;
    struct task *probe = task_create("lua-closed-lock", oom_lock_probe,
                                     (void *)&lock_free);
    TEST_ASSERT_NOT_NULL(probe);
    scheduler_add_task(probe);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("shell lock free", &lock_free,
                                            TEST_WAIT_S(2)) >= 0,
                             "the shell lock stayed held");
    lk_end("session_closed", 0, 0, 0, &base);
}

/*
 * A script holds one of each thing that it or its session owns (Lua memory,
 * subscriptions, the file of an `xput`, the shell lock), and has finalizers
 * that would give them back. The first one that runs does not end, so the
 * others are dropped. Everything must be free all the same: the next session
 * takes the same again, for more rounds than there are wildcard places (8) or
 * file handles (4).
 */
#define SH_ROUNDS  5u

static void sh_end(void)
{
    lua_slm_close_grace_ms_for_test = 1000;
    lua_slm_close_limit_ms_for_test = 2000;
    (void)shell_execute("rm /mnt/files/sc_held");
}

static void test_session_closed_frees_all(void)
{
    static const char script[] =
        "lua-admin -e \"M = string.rep('m', 200000) "
        "local h = { slm.msg_subscribe('/sh/a', print), "
        "slm.msg_subscribe('/sh/b/*', print), slm.msg_subscribe('/sh/c/*', print) } "
        "assert(#h == 3) "
        "assert(slm.shell_exec('xput begin /mnt/files/sc_held 4') == 0) "
        "X = setmetatable({}, { __gc = function() print('RAN') "
        "slm.shell_exec('xput abort') M = nil "
        "for i = 1, 3 do slm.msg_unsubscribe(h[i]) end end }) "
        "Y = setmetatable({}, { __gc = function() while true do end end }) "
        "print('go')\"";
    sc_setup();
    /* Takes the shell lock at the end. Made now, because each round's task
     * gets the struct of the last one, and a lock that was kept would count
     * as its own. */
    static volatile bool lock_free;
    lock_free = false;
    struct task *probe = task_create("lua-held-lock", oom_lock_probe,
                                     (void *)&lock_free);
    TEST_ASSERT_NOT_NULL(probe);
    struct lk_usage base;
    (void)shell_execute("touch /mnt/files/sc_held");
    lk_begin(&base);
    lua_slm_close_grace_ms_for_test = 100;
    lua_slm_close_limit_ms_for_test = 200;
    uint32_t started = 0, ended = 0, ran = 0;
    for (uint32_t i = 0; i < SH_ROUNDS; i++) {
        struct sc_run *r = &sc_runs[0];
        const bool ok = sc_start(r, script, NULL);
        if (!ok) {
            uart_printf("  session-closed frees all: round %u: %s\n", i, r->out);
        }
        r->closed = true;
        started += ok ? 1u : 0u;
        ended += sc_finish(r) ? 1u : 0u;
        ran += strstr(r->out, "RAN") != NULL ? 1u : 0u;
    }
    sh_end();
    uart_printf("  session-closed frees all: started=%u ended=%u ran=%u of %u\n",
                started, ended, ran, SH_ROUNDS);
    lk_end("session_closed_frees_all", SH_ROUNDS, 0, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(started == SH_ROUNDS,
                             "a new session could not take the same (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(ended == SH_ROUNDS, "the script went on (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(ran == 0, "no finalizer was dropped");
    scheduler_add_task(probe);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("shell lock free", &lock_free,
                                            TEST_WAIT_S(2)) >= 0,
                             "the shell lock stayed held (#1695)");
}

/* A subscription made by a finalizer while its state is closed has no state
 * to belong to: refused, or it would stay for ever. */
static void test_lua_subscribe_in_close(void)
{
    struct lk_usage base;
    lk_begin(&base);
    bool ok = true;
    for (uint32_t i = 0; i < 40u && ok; i++) {      /* there are 32 entries */
        lua_State *L = lua_slm_newstate();
        ok = L && luaL_dostring(L,
            "local function f() slm.msg_subscribe('/sh/d', print) "
            "slm.msg_subscribe('/sh/e/*', print) end "
            "X = setmetatable({}, { __gc = f })") == LUA_OK;
        lua_slm_close(L);
    }
    TEST_ASSERT_TRUE(ok);
    const bool usable = luaL_dostring(lk_L,
        "assert(slm.msg_subscribe('/sh/d', print)) "
        "assert(slm.msg_subscribe('/sh/e/*', print))") == LUA_OK;
    uart_printf("  subscribe in close: usable=%d\n", usable);
    lk_end("subscribe_in_close", 0, 0, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(usable, "no subscription left for a new state");
}

/* What the script sees: the bytes that arrived before the close, then the
 * error, and time to clean up. slm.sleep raises the same error. */
static void test_session_closed_error(void)
{
    sc_setup();
    struct sc_run *r = &sc_runs[0];
    const bool started = sc_start(r,
        "lua -e \"assert(slm.try_getc() == nil) print('go') "
        "while slm.try_getc() ~= '1' do end "
        "local c = slm.try_getc() "
        "local ok, e = pcall(slm.try_getc) "
        "local ok2, e2 = pcall(slm.sleep, 1) "
        "local n = 0 for i = 1, 1000 do n = n + 1 end "
        "print('c=' .. c .. ' ' .. tostring(ok) .. ' ' .. tostring(e) .. '; ' "
        ".. tostring(ok2) .. ' ' .. tostring(e2) .. '; n=' .. n)\"", NULL);
    r->close_with_input = true;
    __atomic_store_n(&r->input, "12", __ATOMIC_RELEASE);
    const bool ended = sc_finish(r);
    uart_printf("  session-closed error: started=%d ended=%d output: %s\n",
                started, ended, r->out);
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE(ended);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(r->out, "c=2 false session closed; false session closed; n=1000"),
        "wrong result after the close (#1695)");
}

/* Wait longer than a script gets after its client is gone. Called when a
 * closed script has ended, so its second is over already. */
static void sc_wait_past_grace(void)
{
    const uint64_t end = timer_get_count() + timer_get_frequency() / 2u;
    while (timer_get_count() < end) {
        task_sleep_ms(10);
    }
}

/* One client gone: a script in another session goes on, for longer than a
 * script gets after its own client is gone. */
static void test_session_closed_only_that_one(void)
{
    sc_setup();
    static const char script[] =
        "lua -e \"print('go') while true do local c = slm.try_getc() "
        "if c == 'q' then break end end print('left by q')\"";
    const bool started0 = sc_start(&sc_runs[0], script, NULL);
    const bool started1 = sc_start(&sc_runs[1], script, NULL);
    sc_runs[0].closed = true;
    const bool ended0 = sc_finish(&sc_runs[0]);
    sc_wait_past_grace();
    const bool alive1 = !sc_is_done(&sc_runs[1]);
    __atomic_store_n(&sc_runs[1].input, "q", __ATOMIC_RELEASE);
    const bool ended1 = sc_finish(&sc_runs[1]);
    uart_printf("  session-closed other: started=%d,%d ended=%d,%d alive=%d "
                "output: %s\n", started0, started1, ended0, ended1, alive1,
                sc_runs[1].out);
    TEST_ASSERT_TRUE(started0 && started1);
    TEST_ASSERT_TRUE_MESSAGE(ended0, "the closed session went on (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(alive1, "a script with its client still there ended");
    TEST_ASSERT_TRUE(ended1);
    TEST_ASSERT_NOT_NULL(strstr(sc_runs[1].out, "left by q"));
}

/* A session task that was pinned to another CPU (slm.task_pin). net_poll()
 * can't stop it there; it ends at a call that it makes, any one, even inside
 * a pcall. */
static void test_session_closed_other_cpu(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    sc_setup();
    sc_cpu = 1;
    const bool started0 = sc_start(&sc_runs[0],
        "lua -e \"print('go') while true do pcall(math.abs, 1) end\"", NULL);
    const bool started1 = sc_start(&sc_runs[1], "lua -e \"print('go') "
        "while true do pcall(slm.try_getc) end\"", NULL);
    sc_runs[0].closed = true;
    sc_runs[1].closed = true;
    const bool ended0 = sc_finish(&sc_runs[0]);
    const bool ended1 = sc_finish(&sc_runs[1]);
    sc_cpu = 0;
    uart_printf("  session-closed cpu1: started=%d,%d ended=%d,%d\n",
                started0, started1, ended0, ended1);
    TEST_ASSERT_TRUE(started0 && started1);
    TEST_ASSERT_TRUE_MESSAGE(ended0 && ended1, "the script went on (#1695)");
}

/* sched_call_while_stopped(), which keeps the session's task from running
 * while net_poll() sets the hook. */
static struct task *volatile ws_target;
static volatile uint32_t ws_count;      /* counted up by the target */
static volatile int ws_in_call;
static volatile bool ws_stop, ws_mover_ready, ws_mover_done, ws_target_done;
static uint32_t ws_ran_in_call;

static void ws_counter(void *arg)
{
    (void)arg;
    while (!ws_stop) {
        ws_count++;
        lk_relax();
    }
    ws_target_done = true;
}

/* On CPU 1: pins the target to its own CPU once the call has begun, and
 * ends, so that the target can run there at once. */
static void ws_mover(void *arg)
{
    (void)arg;
    ws_mover_ready = true;
    while (!__atomic_load_n(&ws_in_call, __ATOMIC_ACQUIRE) && !ws_stop) {
        lk_relax();
    }
    (void)sched_set_task_affinity(ws_target, 1);
    ws_mover_done = true;
}

static void ws_call(void *arg)
{
    (void)arg;
    const uint32_t before = ws_count;
    __atomic_store_n(&ws_in_call, 1, __ATOMIC_RELEASE);
    const uint64_t end = timer_get_count() + timer_get_frequency() / 50u;
    while (timer_get_count() < end) {
        lk_relax();
    }
    ws_ran_in_call = ws_count - before;
}

static void ws_note(void *arg)
{
    *(bool *)arg = true;
}

static void test_session_closed_task_stopped(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    TEST_ASSERT_TRUE_MESSAGE(cpu_id() == 0, "the test runs on CPU 0");
    ws_count = 0;
    ws_in_call = 0;
    ws_ran_in_call = 0;
    ws_stop = ws_mover_ready = ws_mover_done = ws_target_done = false;

    bool self = false;
    const bool self_ret = sched_call_while_stopped(task_current(), ws_note, &self);

    struct task *t = task_create("ws_count", ws_counter, NULL);
    TEST_ASSERT_NOT_NULL(t);
    t->cpu_affinity = 0;
    ws_target = t;
    bool unqueued = false;
    const bool unqueued_ret = sched_call_while_stopped(t, ws_note, &unqueued);

    const uint32_t own_affinity = task_current()->cpu_affinity;
    (void)sched_set_task_affinity(task_current(), 0);   /* stay on CPU 0 */
    struct task *m = task_create("ws_mover", ws_mover, NULL);
    if (m) {
        m->cpu_affinity = 1;
        scheduler_add_task(m);
        (void)test_wait_flag("ws mover", &ws_mover_ready, 5000000u);
    }
    /* Masked until the target runs on CPU 1: a task that runs here when it is
     * pinned to CPU 1 stays here. */
    irq_flags_t flags = irq_save();
    scheduler_add_task(t);
    const bool called = sched_call_while_stopped(t, ws_call, NULL);
    const uint32_t ran = ws_ran_in_call;
    const uint32_t c0 = ws_count;
    const uint64_t end = timer_get_count() + 5u * timer_get_frequency();
    while ((!ws_mover_done || ws_count == c0) && timer_get_count() < end) {
        lk_relax();
    }
    const bool runs = ws_mover_done && ws_count != c0;
    bool other = false;
    const bool other_ret = sched_call_while_stopped(t, ws_note, &other);
    irq_restore(flags);
    (void)sched_set_task_affinity(task_current(), own_affinity);
    ws_stop = true;
    (void)test_wait_flag("ws target", &ws_target_done, 5000000u);

    uart_printf("  session-closed stopped: self=%d unqueued=%d called=%d ran=%u "
                "moved=%d other=%d\n", self, unqueued, called, ran, runs, other);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_TRUE(self && self_ret);
    TEST_ASSERT_FALSE(unqueued || unqueued_ret);
    TEST_ASSERT_TRUE_MESSAGE(called, "not called for a task queued here");
    TEST_ASSERT_TRUE_MESSAGE(ran == 0, "the task ran during the call (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(runs, "the re-pinned task did not run on CPU 1");
    TEST_ASSERT_FALSE_MESSAGE(other || other_ret, "called for a task on CPU 1");
}

/* A Lua task belongs to no session: started from a script whose client then
 * goes away, it goes on, with slm.sleep() and without. */
static void test_session_closed_lua_task_goes_on(void)
{
    sc_setup();
    struct lk_usage base;
    lk_begin(&base);
    sc_cpu = 0;
    struct sc_run *r = &sc_runs[0];
    const bool started = sc_start(r,
        "lua-admin -e \"local id = slm.task_create('sc_bg', function() "
        "while true do slm.sleep(20) for i = 1, 1000 do end end end) "
        "print('id=' .. id .. ' go') while true do end\"", NULL);
    struct lk_wait bg = { 0 };
    const char *p = strstr(r->out, "id=");
    for (p = p ? p + 3 : ""; *p >= '0' && *p <= '9'; p++) {
        bg.id = bg.id * 10u + (uint32_t)(*p - '0');
    }
    r->closed = true;
    const bool ended = sc_finish(r);
    sc_wait_past_grace();
    const bool alive = bg.id != 0 && !lk_has_ended(&bg);
    const bool killed = alive && lk_shell_kill(bg.id);
    uart_printf("  session-closed lua_task: started=%d id=%u ended=%d alive=%d\n",
                started, bg.id, ended, alive);
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE_MESSAGE(ended, "the script went on (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(alive, "a Lua task ended with the session that "
                                    "started it");
    TEST_ASSERT_TRUE(killed);
    lk_end("session_closed_lua_task", 1, 0, 0, &base);
}

/*
 * net_poll() while the state of a closed session is being closed. The watch
 * must end before the lua_State is freed, at whatever point the poll runs.
 *
 * Polls are forced before and after each free, and before each finalizer. The
 * latter is in GCTM(), after it turned hooks off and before Lua looks for a
 * call hook: a poll there turns them on, so the finalizer's call is hooked.
 * The closing task has another CPU poll and waits for it, so that the poll
 * does step 1 only, as when net_pump runs while the task does. A poll in the
 * task itself does both steps.
 */
#define CP_EVERY_STEP  UINT32_MAX
#define CP_NO_STEP     (UINT32_MAX - 1u)
#define CP_STRIDE      8u               /* 1 tries each step alone: 3 s */
#define CP_STRESS      200u             /* closes; more with TEST_REPEAT */

static struct task *volatile cp_task;   /* polls are forced in this task */
static uint32_t cp_at;                  /* at this step, or CP_* */
static uint32_t cp_step;
static uint32_t cp_outlived;            /* watched after the free */
static uint32_t cp_c_finalizers, cp_lua_finalizers, cp_loops_done;

static bool cp_remote;                  /* have cp_poller() poll */
static volatile bool cp_on_request;     /* it polls only when asked */
static volatile uint32_t cp_asked, cp_polls;
static volatile bool cp_stop, cp_poller_ended;

static void cp_poller(void *arg)
{
    (void)arg;
    while (!cp_stop) {
        if (cp_on_request &&
            __atomic_load_n(&cp_asked, __ATOMIC_ACQUIRE) == cp_polls) {
            lk_relax();
            continue;
        }
        lua_slm_poll_closed_sessions();
        __atomic_store_n(&cp_polls, cp_polls + 1u, __ATOMIC_RELEASE);
        for (uint32_t i = 0; !cp_on_request && i < (cp_polls & 63u); i++) {
            lk_relax();
        }
    }
    __atomic_store_n(&cp_poller_ended, true, __ATOMIC_RELEASE);
}

/* On another CPU than the caller, which must not move. */
static bool cp_poller_start(bool on_request)
{
    cp_on_request = on_request;
    cp_asked = cp_polls = 0;
    cp_stop = cp_poller_ended = false;
    struct task *t = task_create("lua-poller", cp_poller, NULL);
    if (!t) {
        return false;
    }
    task_set_affinity(t, cpu_id() == 1u ? 0u : 1u);
    scheduler_add_task(t);
    return true;
}

static bool cp_poller_stop(void)
{
    cp_stop = true;
    return test_wait_flag("lua poller", &cp_poller_ended, 5000000u) >= 0;
}

static void cp_poll(void)
{
    if (cp_at == CP_EVERY_STEP || cp_at == cp_step) {
        if (cp_remote) {
            const uint32_t n = cp_asked + 1u;
            __atomic_store_n(&cp_asked, n, __ATOMIC_RELEASE);
            while (__atomic_load_n(&cp_polls, __ATOMIC_ACQUIRE) != n) {
                lk_relax();
            }
        } else {
            lua_slm_poll_closed_sessions();
        }
    }
    cp_step++;
}

static void cp_free_hook(bool state_freed)
{
    if (cp_task != task_current()) {
        return;
    }
    if (state_freed && lua_slm_session_watches_for_test() != 0) {
        cp_outlived++;                  /* a poll would write to freed memory */
        return;
    }
    cp_poll();
}

static void cp_pcall_hook(void)
{
    if (cp_task && cp_task == task_current()) {
        cp_poll();
    }
}

static int cp_c_finalizer(lua_State *L)
{
    (void)L;
    cp_c_finalizers++;
    return 0;
}

static int cp_lua_finalizer(lua_State *L)
{
    (void)L;
    cp_lua_finalizers++;
    return 0;
}

static int cp_loop_done(lua_State *L)
{
    (void)L;
    cp_loops_done++;
    return 0;
}

/* A state with two finalizers in Lua, with `loop` one that takes seconds, and
 * one in C. The last one made runs first: a poll at its call hooks the call,
 * and drops the others. Closed like the REPL's state when its session is
 * over. */
static bool cp_close_one(bool loop, uint32_t at)
{
    lua_State *L = lua_slm_newstate();
    if (!L) {
        return false;
    }
    lua_register(L, "c_finalizer", cp_c_finalizer);
    lua_register(L, "lua_finalizer", cp_lua_finalizer);
    lua_register(L, "loop_done", cp_loop_done);
    const bool ok = luaL_dostring(L,
        "B = setmetatable({}, { __gc = function() lua_finalizer() end }) "
        "C = setmetatable({}, { __gc = function() pcall(lua_finalizer) end })")
        == LUA_OK && (!loop || luaL_dostring(L,
        "D = setmetatable({}, { __gc = function() "
        "for i = 1, 100000000 do end loop_done() end })") == LUA_OK) &&
        luaL_dostring(L,
        "A = setmetatable({}, { __gc = c_finalizer })") == LUA_OK;
    cp_step = 0;
    cp_at = at;
    cp_task = at == CP_NO_STEP ? NULL : task_current();
    lua_slm_session_close(L);
    cp_task = NULL;
    return ok;
}

static void cp_begin(void)
{
    cp_c_finalizers = cp_lua_finalizers = cp_loops_done = cp_outlived = 0;
    lua_slm_free_hook_for_test = cp_free_hook;
    lua_slm_pcall_hook_for_test = cp_pcall_hook;
    lua_slm_close_grace_ms_for_test = 0;    /* the hook raises at once */
    lua_slm_close_limit_ms_for_test = 0;
}

static void cp_end(void)
{
    cp_task = NULL;
    cp_remote = false;
    lua_slm_free_hook_for_test = NULL;
    lua_slm_pcall_hook_for_test = NULL;
    lua_slm_close_grace_ms_for_test = 1000;
    lua_slm_close_limit_ms_for_test = 2000;
}

static void test_session_closed_poll_in_close(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    struct lk_usage base;
    lk_begin(&base);
    cp_begin();
    /* At every step, by the task itself and by another CPU. The finalizers
     * get the hook before they start. */
    bool ok = cp_close_one(true, CP_EVERY_STEP);
    uint32_t left = lua_slm_session_watches_for_test() != 0;
    cp_remote = cp_poller_start(true);
    TEST_ASSERT_TRUE(cp_remote);
    ok = cp_close_one(true, CP_EVERY_STEP) && ok;
    left += lua_slm_session_watches_for_test() != 0;
    const uint32_t steps = cp_step;
    const uint32_t all_c = cp_c_finalizers, all_loops = cp_loops_done;
    /* At one step only: all of the first and last, and some between, where
     * lua_close() frees one object after the other. */
    uint32_t closes = 2;
    for (uint32_t at = 0; at < steps;
         at += (at < 16u || at + 32u > steps) ? 1u : CP_STRIDE) {
        ok = cp_close_one(false, at) && ok;
        left += lua_slm_session_watches_for_test() != 0;
        closes++;
        lua_slm_poll_closed_sessions();
    }
    const uint32_t c_runs = cp_c_finalizers;
    ok = cp_poller_stop() && ok;
    cp_end();
    uart_printf("  session-closed poll in close: steps=%u closes=%u outlived=%u "
                "left=%u c_finalizers=%u loops_done=%u\n", steps, closes,
                cp_outlived, left, c_runs, all_loops);
    lk_end("session_closed_poll", 0, 0, 0, &base);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE_MESSAGE(steps > 4u, "no poll was forced");
    TEST_ASSERT_TRUE_MESSAGE(cp_outlived == 0 && left == 0,
                             "a state was watched after it was freed (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(all_c == 2u && c_runs == closes,
                             "the hook replaced a C finalizer's call (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(all_loops == 0, "a long finalizer was not ended");
}

/* The same with nothing forced: another CPU polls all the time. */
static void test_session_closed_poll_stress(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    struct lk_usage base;
    lk_begin(&base);
    cp_begin();
    bool ok = cp_poller_start(false);
    TEST_ASSERT_TRUE(ok);
    uint32_t left = 0;
    for (uint32_t i = 0; i < CP_STRESS; i++) {
        ok = cp_close_one(false, CP_NO_STEP) && ok;
        left += lua_slm_session_watches_for_test() != 0;
    }
    const bool ended = cp_poller_stop();
    const uint32_t c_runs = cp_c_finalizers, cut = 2u * CP_STRESS - cp_lua_finalizers;
    cp_end();
    uart_printf("  session-closed poll stress: closes=%u polls=%u left=%u "
                "c_finalizers=%u lua_finalizers_ended=%u\n", CP_STRESS, cp_polls,
                left, c_runs, cut);
    lk_end("session_closed_stress", 0, 0, 0, &base);
    TEST_ASSERT_TRUE(ok && ended);
    TEST_ASSERT_TRUE_MESSAGE(left == 0, "a state was watched after it was "
                                        "freed (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(c_runs == CP_STRESS, "a C finalizer did not run");
    TEST_ASSERT_TRUE_MESSAGE(cut != 0, "no poll met a closing state");
}

int test_suite_lua_task_kill(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_lua_task_end_releases);
    RUN_TEST(test_lua_kill_never_ran);
    RUN_TEST(test_lua_kill_sleeping);
    RUN_TEST(test_lua_kill_ready);
    RUN_TEST(test_lua_kill_running);
    RUN_TEST(test_lua_kill_churn);
    RUN_TEST(test_lua_kill_at_exit);
    RUN_TEST(test_lua_kill_no_finalizers);
    RUN_TEST(test_lua_end_context_reused);
    RUN_TEST(test_lua_close_twice);
    RUN_TEST(test_lua_kill_mid_alloc);
    RUN_TEST(test_lua_heap_release_time);
    lk_close_all();
    RUN_TEST(test_lua_oom_newstate);
    lk_close_all();
    RUN_TEST(test_lua_oom_newstate_admin);
    lk_close_all();
    RUN_TEST(test_lua_oom_lua_command);
    lk_close_all();
    RUN_TEST(test_lua_oom_lua_repl);
    lk_close_all();
    RUN_TEST(test_lua_oom_error_number);
    lk_close_all();
    RUN_TEST(test_lua_oom_error_in_close);
    lk_close_all();
    RUN_TEST(test_lua_oom_task_state);
    lk_close_all();
    RUN_TEST(test_lua_callback_one_call);
    cb_unbind();
    lk_close_all();
    RUN_TEST(test_lua_callback_order);
    cb_unbind();
    lk_close_all();
    RUN_TEST(test_lua_callback_error);
    cb_unbind();
    lk_close_all();
    RUN_TEST(test_lua_callback_sleep_yield);
    cb_unbind();
    lk_close_all();
    RUN_TEST(test_lua_callback_data_stable);
    cb_unbind();
    lk_close_all();
    RUN_TEST(test_lua_callback_kill);
    cb_unbind();
    lk_close_all();
    RUN_TEST(test_lua_callback_oom);
    cb_unbind();
    lk_close_all();
    RUN_TEST(test_session_closed_poll_in_close);
    cp_end();
    lk_close_all();
    RUN_TEST(test_session_closed_poll_stress);
    cp_end();
    lk_close_all();
    RUN_TEST(test_lua_subscribe_in_close);
    lk_close_all();
    RUN_TEST(test_session_closed_frees_all);
    sh_end();
    lk_close_all();
    RUN_TEST(test_session_closed_error);
    RUN_TEST(test_session_closed_only_that_one);
    RUN_TEST(test_session_closed_other_cpu);
    sc_cpu = 0;
    RUN_TEST(test_session_closed_task_stopped);
    RUN_TEST(test_session_closed_lua_task_goes_on);
    lk_close_all();
    /* Last: a failure here can leave the shell lock held. */
    RUN_TEST(test_session_closed_scripts);
    sc_pump_stop();
    lk_close_all();
    RUN_TEST(test_lua_oom_lua_admin_command);
    lk_close_all();    /* a failed TEST_ASSERT can have left them open */
    return UNITY_END();
}

#endif /* ENABLE_BOOT_TESTS */
