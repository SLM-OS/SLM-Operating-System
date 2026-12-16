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
 *     normal release and the exit; every resource must come back exactly
 *     once (a second release shows as a count below the baseline or as a
 *     corrupted heap);
 *   - test_lua_kill_churn: 40 spawns and kills in a row all get a task;
 *   - test_lua_kill_no_finalizers: the killed script has a __gc finalizer
 *     that publishes and sleeps. It runs when the function returns and must
 *     not run for a kill, whose release can be inside schedule();
 *   - test_lua_kill_mid_alloc: killed inside the Lua allocator, after the
 *     old block of a growing table is freed and before Lua stores the new
 *     pointer. lua_close() on that state would free the old block again and lose the new one;
 *   - test_lua_heap_release_time: lua_heap_free_owner() on a heap split into
 *     the most blocks it can hold; prints how long IRQs stay masked.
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
#include "shell_internal.h"
/* As the lua library target is built (see test_s5_l6.c). */
#define LUA_USE_C89 1
#define LUA_32BITS 1
#define LUAI_MAXSTACK 15000
#include "../lib/lua/src/lua.h"
#include "../lib/lua/src/lauxlib.h"

#include <stdbool.h>
#include <stdint.h>

#if defined(ENABLE_BOOT_TESTS)

#define LK_KILLS        3u      /* per state test: 4 of them stay under 16 */
#define LK_END_SPAWNS   20u
#define LK_CHURN        40u     /* > 2 * LUA_TASK_MAX_CTX */
#define LK_EXIT_SPAWNS  64u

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

static bool lk_is_back(void *ctx)
{
    const struct lk_usage *base = ctx;
    struct lk_usage now;
    lk_measure(&now);
    return now.lua.task_ctxs == base->lua.task_ctxs &&
           now.lua.state_slots == base->lua.state_slots &&
           now.lua.states == base->lua.states &&
           now.lua.msg_subs == base->lua.msg_subs &&
           now.lua.heap_bytes == base->lua.heap_bytes &&
           now.free_pages >= base->free_pages;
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
                "ctxs=%d state_slots=%d states=%d subs=%d heap_bytes=%d "
                "pages=%d back=%d\n",
                name, n, bad_setup, bad_kill,
                (int)now.lua.task_ctxs - (int)base->lua.task_ctxs,
                (int)now.lua.state_slots - (int)base->lua.state_slots,
                (int)now.lua.states - (int)base->lua.states,
                (int)now.lua.msg_subs - (int)base->lua.msg_subs,
                (int)now.lua.heap_bytes - (int)base->lua.heap_bytes,
                (int)((long)base->free_pages - (long)now.free_pages),
                waited >= 0);
    lk_close_all();
    TEST_ASSERT_TRUE_MESSAGE(now.lua.task_ctxs == base->lua.task_ctxs,
                             "killed Lua tasks kept their context slots (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(now.lua.state_slots == base->lua.state_slots,
                             "killed Lua tasks kept their lua_State slots (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(now.lua.states == base->lua.states,
                             "killed Lua tasks are still in the live-state count (#1555)");
    TEST_ASSERT_TRUE_MESSAGE(now.lua.msg_subs == base->lua.msg_subs,
                             "killed Lua tasks kept their subscriptions (#1555)");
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

static volatile uint32_t lk_hold_stop;
static volatile int lk_holding;

/* Occupies its CPU without calling schedule(). */
static void lk_holder(void *arg)
{
    (void)arg;
    __atomic_fetch_add(&lk_holding, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&lk_hold_stop, __ATOMIC_ACQUIRE)) {
#if defined(PLATFORM_X86_64)
        __asm__ volatile("pause" ::: "memory");
#else
        __asm__ volatile("yield" ::: "memory");
#endif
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

static void test_lua_kill_at_exit(void)
{
    struct lk_usage base;
    lk_begin(&base);
    uint32_t killed = 0, ended = 0, bad_setup = 0;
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
    for (uint32_t i = 0; i < LK_EXIT_SPAWNS && bad_setup == 0; i++) {
        uint32_t id = lk_spawn(code);
        if (id == 0) {
            bad_setup++;
            break;
        }
        uint64_t from = timer_get_count();
        uint64_t delay = span * (i + 1u) / LK_EXIT_SPAWNS;
        while (timer_get_count() - from < delay) {
            yield();
        }
        if (lk_lua_kill(id)) {
            killed++;
        } else {
            ended++;            /* finished first: its own release */
            if (!lk_wait_end("lk_exit", id)) {
                bad_setup++;
            }
        }
    }
    uart_printf("  lua-kill at_exit: span_us=%u killed=%u ended=%u\n",
                (uint32_t)(span * 1000000u / timer_get_frequency()),
                killed, ended);
    lk_end("at_exit", LK_EXIT_SPAWNS, bad_setup, 0, &base);
    TEST_ASSERT_TRUE_MESSAGE(killed > 0, "no kill landed before the exit");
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
    RUN_TEST(test_lua_kill_mid_alloc);
    RUN_TEST(test_lua_heap_release_time);
    lk_close_all();     /* a failed TEST_ASSERT can have left them open */
    return UNITY_END();
}

#endif /* ENABLE_BOOT_TESTS */
