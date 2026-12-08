/*
 * test_s5_l6.c - Regression tests for the lock-section audit's unsafe
 * rows (scheduler-correctness gauntlet S5, epic #1365;
 * docs/archive/structural/locks-1-audit.md).
 *
 * Each test reproduces one row's hang or blocking call deterministically
 * and fails on the code it was written against. Tests that reproduce a
 * hang put the stuck work on CPU 1 and watch it from the harness on
 * CPU 0; after a timeout they free the stuck waiter through a test-only
 * release (the "rescue") so the suite reports the failure and goes on.
 *
 *   - test_s5_heap_holder_high_waiter_same_cpu (#1441, #1435): a LOW task
 *     on CPU 1 holds the Rust heap lock (exactly as an allocation does);
 *     a HIGH task queued on CPU 1 then allocates. With the plain
 *     LockedHeap spin lock the holder can be preempted, so the HIGH
 *     allocator spins forever (strict priority picks it again at every
 *     tick): a livelock with IRQs on. The heap lock must be IRQ-saving:
 *     the holder is never preempted inside it.
 *   - test_s5_heap_holder_masked_waiter_same_cpu (#1435): the same, with
 *     the HIGH task allocating with IRQs masked (an ISR, an irqsave
 *     section): the #1093 shape, an IRQs-off spin on a preempted holder.
 *   - test_s5_syscall_infer_with_engine_lock_held (#1439, ARM64): a task
 *     on CPU 1 holds the inference engine lock and sleeps; an EL0 task on
 *     CPU 1 issues SYS_INFER. With syscalls running IRQs masked the
 *     syscall spins in lock_yielding without yielding and the holder
 *     never runs again. The syscall must run with the task's IRQ state.
 *   - test_s5_lua_subscribe_oom_releases_lock (#1449): msg.subscribe
 *     under a Lua allocator that fails, at the point where luaL_ref must
 *     grow the registry. The memory error must not leave
 *     lua_msg_subs_lock held or IRQs masked.
 *   - test_s5_ai_hailo_assign_cpu_never_runs_device (#1448, AI_SCHED):
 *     ai_hailo's assign_cpu, called with IRQs masked as the tick's
 *     sleeper wake does, must not run the inference device (whose Hailo
 *     backend takes a pi_mutex and sleeps). A fake device stands in for
 *     the Hailo and records the context of every run().
 *   - test_s5_irqsave_section_blocks_tick (#1440): no timer tick is taken
 *     on a CPU while it holds a spin_lock_irqsave section. Trivially true
 *     where the tick is an IRQ; the case it guards is PI5_FIQ_TIMER on
 *     Pi 5, where the tick is an FIQ (hardware only).
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/task.h"
#include "../include/sched.h"
#include "../include/smp.h"
#include "../include/spinlock.h"
#include "../include/arch.h"
#include "../include/kprintf.h"
#include "../include/slm_ffi.h"
#include "../include/lua_slm.h"
/* The lua library target is built with these (CMakeLists.txt, "Lua
 * configuration defines"); the kernel target is not. Without them this
 * file's LUA_REGISTRYINDEX (-LUAI_MAXSTACK - 1000) and lua_Integer would
 * not match the library's. */
#define LUA_USE_C89 1
#define LUA_32BITS 1
#define LUAI_MAXSTACK 15000
#include "../lib/lua/src/lua.h"
#include "../lib/lua/src/lauxlib.h"
#ifdef CONFIG_AI_SCHEDULER
#include "../include/sched_policy.h"
#include "../include/inference_device.h"
#include "../sched/ai/ai_policy_hailo.h"
#include "../sched/ai/ai_types.h"
#endif

#include <stdbool.h>
#include <stdint.h>

#define S5_CPU        1u      /* where the stuck work runs */
#define S5_WAIT_MS    1000u   /* how long the harness waits before a rescue */

/* runtime/src/lib.rs */
extern void rust_test_heap_hold(void (*cb)(void *), void *arg);
extern void rust_test_heap_rescue(void);
extern int  rust_test_heap_alloc_free(size_t bytes);
extern void rust_test_engine_lock_hold(void);
extern void rust_test_engine_lock_release(void);
extern int  rust_test_engine_lock_held(void);
#ifdef CONFIG_LOCKDEP
extern uint32_t rust_lockdep_report_count(void);
#endif

static uint64_t s5_now_ms(void)
{
    return slm_get_time_ns() / 1000000u;
}

/* Sleep-poll a flag from the harness (CPU 0) for up to `ms`. */
static bool s5_wait(volatile int *flag, uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++) {
        if (*flag) {
            return true;
        }
        task_sleep_ms(1);
    }
    return *flag != 0;
}

static struct task *s5_spawn(const char *name, task_entry_t entry, uint8_t pri)
{
    struct task *t = task_create_with_priority(name, entry, NULL, pri);
    if (t) {
        task_set_affinity(t, S5_CPU);
        scheduler_add_task_to_cpu(t, S5_CPU);
    }
    return t;
}

/* ---------- Rust heap lock: LOW holder, HIGH allocator, one CPU -------- */

static volatile int hp_masked_waiter;
static volatile int hp_holder_in;      /* holder is inside the heap lock */
static volatile int hp_holder_out;     /* holder's callback has returned */
static volatile int hp_holder_done;
static volatile int hp_waiter_started;
static volatile int hp_waiter_done;
static volatile int hp_holder_saw_waiter;

#define HP_HOLD_MS 30u   /* > 2 ticks at 100 Hz */

/* Runs with the heap lock held. Busy-waits only: no yield or sleep (the
 * fixed lock runs this with IRQs masked). */
static void hp_holder_cb(void *arg)
{
    (void)arg;
    hp_holder_in = 1;
    uint64_t t0 = s5_now_ms();
    while (!hp_waiter_started && s5_now_ms() - t0 < HP_HOLD_MS) {
        __asm__ volatile("" ::: "memory");
    }
    hp_holder_saw_waiter = hp_waiter_started;
    hp_holder_out = 1;
}

static void hp_holder_entry(void *arg)
{
    (void)arg;
    rust_test_heap_hold(hp_holder_cb, NULL);
    hp_holder_done = 1;
    task_exit();
}

static void hp_waiter_entry(void *arg)
{
    (void)arg;
    hp_waiter_started = 1;
    if (hp_masked_waiter) {
        irq_flags_t f = irq_save();
        (void)rust_test_heap_alloc_free(64);
        irq_restore(f);
    } else {
        (void)rust_test_heap_alloc_free(64);
    }
    hp_waiter_done = 1;
    task_exit();
}

static void s5_heap_case(bool masked)
{
    if (cpu_count <= S5_CPU) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    hp_masked_waiter = masked ? 1 : 0;
    hp_holder_in = 0;
    hp_holder_out = 0;
    hp_holder_done = 0;
    hp_waiter_started = 0;
    hp_waiter_done = 0;
    hp_holder_saw_waiter = 0;

    struct task *holder = s5_spawn("s5-heap-low", hp_holder_entry, TASK_PRIORITY_LOW);
    TEST_ASSERT_NOT_NULL(holder);
    bool in = s5_wait(&hp_holder_in, S5_WAIT_MS);
    struct task *waiter = NULL;
    if (in) {
        waiter = s5_spawn("s5-heap-high", hp_waiter_entry, TASK_PRIORITY_HIGH);
    }
    bool done = waiter && s5_wait(&hp_waiter_done, S5_WAIT_MS);
    bool rescued = false;
    if (waiter && !done && !hp_holder_out) {
        rescued = true;
        uart_printf("[S5] heap: allocator on CPU %u stuck behind a preempted holder "
                    "(%s waiter); rescuing\n", S5_CPU, masked ? "IRQs-masked" : "IRQs-on");
        rust_test_heap_rescue();
        (void)s5_wait(&hp_waiter_done, S5_WAIT_MS);
    }
    bool holder_done = s5_wait(&hp_holder_done, S5_WAIT_MS);

    TEST_ASSERT_TRUE_MESSAGE(in, "LOW holder never took the heap lock");
    TEST_ASSERT_NOT_NULL(waiter);
    TEST_ASSERT_FALSE_MESSAGE(rescued,
        "HIGH allocator on the holder's CPU hung until rescued: the heap lock "
        "holder was preempted (#1435/#1441)");
    TEST_ASSERT_FALSE_MESSAGE(hp_holder_saw_waiter,
        "the HIGH task ran while the LOW task held the heap lock (holder preempted)");
    TEST_ASSERT_TRUE(hp_waiter_done);
    TEST_ASSERT_TRUE(holder_done);
}

static void test_s5_heap_holder_high_waiter_same_cpu(void)
{
    s5_heap_case(false);
}

static void test_s5_heap_holder_masked_waiter_same_cpu(void)
{
    s5_heap_case(true);
}

/* ---------- EL0 SYS_INFER while a task holds ENGINE_LOCK --------------- */

#if !defined(PLATFORM_X86_64)
extern void user_infer_smoke_main(void *arg);

static volatile int ei_locked;
static volatile int ei_rescued;
static volatile int ei_holder_done;

#define EI_HOLD_MS 20u

static void ei_holder_entry(void *arg)
{
    (void)arg;
    rust_test_engine_lock_hold();
    ei_locked = 1;
    task_sleep_ms(EI_HOLD_MS);
    if (!ei_rescued) {
        rust_test_engine_lock_release();
    }
    ei_holder_done = 1;
    task_exit();
}

static bool ei_task_gone(uint32_t id)
{
    struct task *cur = task_get(id);
    return !cur || cur->id != id || cur->state == TASK_TERMINATED;
}

static void test_s5_syscall_infer_with_engine_lock_held(void)
{
    if (cpu_count <= S5_CPU) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
#ifdef CONFIG_LOCKDEP
    uint32_t reports_before = rust_lockdep_report_count();
#endif
    ei_locked = 0;
    ei_rescued = 0;
    ei_holder_done = 0;

    struct task *holder = s5_spawn("s5-engine-hold", ei_holder_entry, TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(holder);
    bool locked = s5_wait(&ei_locked, S5_WAIT_MS);
    TEST_ASSERT_TRUE_MESSAGE(locked, "holder never took ENGINE_LOCK");

    struct task *u = task_create_user("s5-infer", user_infer_smoke_main, NULL,
                                      TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(u);
    uint32_t uid = u->id;
    task_set_affinity(u, S5_CPU);
    scheduler_add_task(u);

    bool finished = false;
    for (uint32_t ms = 0; ms < S5_WAIT_MS && !finished; ms++) {
        finished = ei_task_gone(uid);
        if (!finished) {
            task_sleep_ms(1);
        }
    }
    if (!finished) {
        ei_rescued = 1;
        uart_printf("[S5] SYS_INFER on CPU %u stuck on ENGINE_LOCK (held=%d); rescuing\n",
                    S5_CPU, rust_test_engine_lock_held());
        rust_test_engine_lock_release();
        for (uint32_t ms = 0; ms < S5_WAIT_MS && !ei_task_gone(uid); ms++) {
            task_sleep_ms(1);
        }
    }
    bool holder_done = s5_wait(&ei_holder_done, S5_WAIT_MS);

    TEST_ASSERT_FALSE_MESSAGE(ei_rescued,
        "EL0 SYS_INFER hung on ENGINE_LOCK held by a task on its CPU (#1439)");
    TEST_ASSERT_TRUE(ei_task_gone(uid));
    TEST_ASSERT_TRUE(holder_done);
    TEST_ASSERT_FALSE(rust_test_engine_lock_held());
#ifdef CONFIG_LOCKDEP
    TEST_ASSERT_TRUE_MESSAGE(rust_lockdep_report_count() == reports_before,
        "a LOCKDEP: rust report (inference::engine waited on with IRQs masked)");
#endif
}
#endif /* !PLATFORM_X86_64 */

/* ---------- msg.subscribe under a failing Lua allocator ---------------- */

extern bool lua_msg_subs_lock_held_for_test(void);
extern void lua_msg_subs_force_unlock_for_test(void);

static lua_Alloc lo_orig;
static void *lo_orig_ud;
static volatile int lo_fail;

/* Fails every allocation and every growth while armed; frees and
 * shrinks still go through. */
static void *lo_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    (void)ud;
    if (lo_fail && nsize > 0 && (ptr == NULL || nsize > osize)) {
        return NULL;
    }
    return lo_orig(lo_orig_ud, ptr, osize, nsize);
}

/* One registry reference, as luaL_ref in l_msg_subscribe takes. */
static int lo_probe_ref(lua_State *L)
{
    lua_pushboolean(L, 1);
    (void)luaL_ref(L, LUA_REGISTRYINDEX);
    return 0;
}

static void test_s5_lua_subscribe_oom_releases_lock(void)
{
    lua_State *L = lua_slm_newstate();
    TEST_ASSERT_NOT_NULL(L);
    lo_orig = lua_getallocf(L, &lo_orig_ud);
    lua_setallocf(L, lo_alloc, NULL);
    TEST_ASSERT_EQUAL_INT(LUA_OK, luaL_dostring(L, "s5cb = function() end"));

    /* Warm the call path (CallInfo) with allocations allowed. */
    lua_pushcfunction(L, lo_probe_ref);
    TEST_ASSERT_EQUAL_INT(LUA_OK, lua_pcall(L, 0, 0, 0));

    /* Take references with the allocator failing until one needs the
     * registry to grow: that one raises LUA_ERRMEM, and so would the
     * next luaL_ref, the one inside msg.subscribe. */
    bool at_boundary = false;
    for (int i = 0; i < 4096 && !at_boundary; i++) {
        lua_pushcfunction(L, lo_probe_ref);
        lo_fail = 1;
        int st = lua_pcall(L, 0, 0, 0);
        lo_fail = 0;
        if (st == LUA_ERRMEM) {
            at_boundary = true;
        }
        lua_settop(L, 0);
    }

    int status = -1;
    bool held = false;
    bool irqs_on = true;
    if (at_boundary) {
        lua_getglobal(L, "slm");
        lua_getfield(L, -1, "msg_subscribe");
        lua_remove(L, -2);
        lua_pushstring(L, "s5/oom");
        lua_getglobal(L, "s5cb");
        lo_fail = 1;
        status = lua_pcall(L, 2, 1, 0);
        lo_fail = 0;
        held = lua_msg_subs_lock_held_for_test();
        irqs_on = arch_irqs_enabled() != 0;
        if (held) {
            uart_puts("[S5] lua: lua_msg_subs_lock left held by msg.subscribe; releasing\n");
            lua_msg_subs_force_unlock_for_test();
        }
        if (!irqs_on) {
            uart_puts("[S5] lua: IRQs left masked by msg.subscribe; unmasking\n");
            arch_irq_enable();
        }
    }
    lua_settop(L, 0);
    lua_setallocf(L, lo_orig, lo_orig_ud);
    lua_slm_close(L);

    TEST_ASSERT_TRUE_MESSAGE(at_boundary, "never reached a registry growth under the failing allocator");
    TEST_ASSERT_TRUE_MESSAGE(status == LUA_ERRMEM,
        "msg.subscribe did not see the allocation failure");
    TEST_ASSERT_FALSE_MESSAGE(held, "LUA_ERRMEM left lua_msg_subs_lock held (#1449)");
    TEST_ASSERT_TRUE_MESSAGE(irqs_on, "LUA_ERRMEM left IRQs masked (#1449)");
}

/* ---------- ai_hailo assign_cpu with IRQs masked ----------------------- */

#ifdef CONFIG_AI_SCHEDULER
extern const struct sched_policy_ops sched_policy_ai_hailo;

static volatile uint32_t fh_runs;
static volatile uint32_t fh_runs_masked;
static volatile uint32_t fh_runs_harness;
static struct task *volatile fh_harness;

static int fh_init(struct inference_device *dev)
{
    (void)dev;
    return INF_OK;
}

static int fh_run(struct inference_device *dev, inference_model_handle_t h,
                  const inference_tensor_t *in, inference_tensor_t *out)
{
    (void)dev;
    (void)h;
    (void)in;
    fh_runs++;
    if (!arch_irqs_enabled()) {
        fh_runs_masked++;
    }
    if (task_current() == fh_harness) {
        fh_runs_harness++;
    }
    int8_t *o = (int8_t *)out->data;
    for (uint32_t i = 0; i < out->n_elems; i++) {
        o[i] = 0;
    }
    o[0] = 1;   /* argmax 0: CPU 0, lower priority, no preempt */
    return INF_OK;
}

static const struct inference_device_ops fh_ops = {
    .name = "s5-fake-hailo",
    .init = fh_init,
    .run  = fh_run,
};

static struct inference_device fh_dev = { .ops = &fh_ops, .initialised = true };

static void fh_idle_entry(void *arg)
{
    (void)arg;
    task_exit();   /* never runs */
}

static void test_s5_ai_hailo_assign_cpu_never_runs_device(void)
{
    fh_runs = 0;
    fh_runs_masked = 0;
    fh_runs_harness = 0;
    fh_harness = task_current();

    TEST_ASSERT_EQUAL_INT(0, sched_policy_ai_hailo.init());
    struct inference_device *prev = ai_policy_hailo_set_device_for_test(&fh_dev);
    ai_policy_hailo_set_model_placeholder((inference_model_handle_t)1,
                                          AI_STATE_DIM, AI_SCHED_N_ACTIONS);
    struct task *t = task_create("s5-hailo-place", fh_idle_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);

    /* The tick's sleeper wake: assign_cpu with IRQs masked. */
    for (int i = 0; i < 20; i++) {
        irq_flags_t f = irq_save();
        (void)sched_policy_ai_hailo.assign_cpu(t);
        irq_restore(f);
        task_sleep_ms(2);
    }

    ai_policy_hailo_set_model_placeholder(INF_INVALID_HANDLE, 0, 0);
    if (sched_policy_ai_hailo.shutdown) {
        sched_policy_ai_hailo.shutdown();
    }
    /* The worker (fixed code) sees the stop within one poll. */
    bool worker_gone = false;
    for (int ms = 0; ms < 500 && !worker_gone; ms++) {
        worker_gone = !ai_policy_hailo_worker_alive_for_test();
        if (!worker_gone) {
            task_sleep_ms(1);
        }
    }
    (void)ai_policy_hailo_set_device_for_test(prev);
    t->state = TASK_TERMINATED;
    task_destroy(t);

    uart_printf("[S5] ai_hailo: device runs=%u masked=%u from-assign_cpu-caller=%u\n",
                (unsigned)fh_runs, (unsigned)fh_runs_masked, (unsigned)fh_runs_harness);
    TEST_ASSERT_TRUE_MESSAGE(fh_runs_masked == 0,
        "ai_hailo assign_cpu ran the inference device with IRQs masked (#1448)");
    TEST_ASSERT_TRUE_MESSAGE(fh_runs_harness == 0,
        "ai_hailo assign_cpu ran the inference device on the caller's path (#1448)");
    TEST_ASSERT_TRUE_MESSAGE(fh_runs > 0, "the policy never ran the inference device");
    TEST_ASSERT_TRUE_MESSAGE(worker_gone, "ai_hailo's decision worker did not exit after shutdown");
}
#endif /* CONFIG_AI_SCHEDULER */

/* ---------- no tick inside a spin_lock_irqsave section ----------------- */

static DEFINE_SPINLOCK(s5_tick_lock);

#define TK_HOLD_MS 50u   /* 5 ticks at 100 Hz */

static void test_s5_irqsave_section_blocks_tick(void)
{
    /* The tick does run on this CPU with IRQs (and FIQs) open. */
    uint32_t cpu = cpu_id();
    uint64_t open0 = sched_diag[cpu].tick;
    uint64_t t0 = s5_now_ms();
    while (s5_now_ms() - t0 < TK_HOLD_MS && cpu_id() == cpu) {
        __asm__ volatile("" ::: "memory");
    }
    bool ticks_open = cpu_id() == cpu && sched_diag[cpu].tick != open0;

    irq_flags_t f = spin_lock_irqsave(&s5_tick_lock);
    cpu = cpu_id();
    uint64_t before = sched_diag[cpu].tick;
    t0 = s5_now_ms();
    while (s5_now_ms() - t0 < TK_HOLD_MS) {
        __asm__ volatile("" ::: "memory");
    }
    uint64_t after = sched_diag[cpu].tick;
    spin_unlock_irqrestore(&s5_tick_lock, f);

    uart_printf("[S5] tick: cpu %u ticks while open=%d, inside irqsave %lu -> %lu\n",
                (unsigned)cpu, ticks_open ? 1 : 0,
                (unsigned long)before, (unsigned long)after);
    TEST_ASSERT_TRUE_MESSAGE(ticks_open, "no tick on this CPU with interrupts open");
    TEST_ASSERT_TRUE_MESSAGE(before == after,
        "a timer tick ran inside a spin_lock_irqsave section (#1440)");
}

int test_suite_s5_l6(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_s5_heap_holder_high_waiter_same_cpu);
    RUN_TEST(test_s5_heap_holder_masked_waiter_same_cpu);
#if !defined(PLATFORM_X86_64)
    RUN_TEST(test_s5_syscall_infer_with_engine_lock_held);
#endif
    RUN_TEST(test_s5_lua_subscribe_oom_releases_lock);
#ifdef CONFIG_AI_SCHEDULER
    RUN_TEST(test_s5_ai_hailo_assign_cpu_never_runs_device);
#endif
    RUN_TEST(test_s5_irqsave_section_blocks_tick);
    return UNITY_END();
}
