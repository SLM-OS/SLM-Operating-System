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
 *     never runs again. The syscall must run with the task's IRQ state:
 *     the DAIF a kernel task runs with, compared live and as saved while
 *     blocked against the holder (a kernel task on the same CPU).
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
 *     on a CPU while it holds a spin_lock_irqsave section, and how the
 *     tick arrived (sched_diag[].fiq_tick: timer PPIs taken as FIQ, counted
 *     on PI5_FIQ_TIMER builds). The case it guards is a PI5_FIQ_TIMER
 *     build on Pi 5 taking the tick as FIQ; on the shipped firmware the
 *     tick is an IRQ there too (hardware only).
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

/* The tests below except the tick test drive locks through test-only
 * hooks (lock holds, force-unlock rescues) that exist only in boot-test
 * builds (ENABLE_BOOT_TESTS; the runtime's boot_test_hooks feature).
 * Every image compiles TEST_SOURCES, so other images get the tick test
 * alone. */
#if defined(ENABLE_BOOT_TESTS)
/* runtime/src/lib.rs */
extern void rust_test_heap_hold(void (*cb)(void *), void *arg);
extern int  rust_test_heap_rescue(void);
extern int  rust_test_heap_alloc_free(size_t bytes);
extern void rust_test_engine_lock_hold(void);
extern void rust_test_engine_lock_release(void);
extern int  rust_test_engine_lock_rescue(void);
extern int  rust_test_engine_lock_held(void);
#ifdef CONFIG_LOCKDEP
extern uint32_t rust_lockdep_report_count(void);
#endif

#endif

static uint64_t s5_now_ms(void)
{
    return slm_get_time_ns() / 1000000u;
}

#if defined(ENABLE_BOOT_TESTS)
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

/* D6 instrument (#1435): the heap's lock-section maxima count heap
 * operations and reset on request. The figures themselves are measured
 * on hardware (`mem`); QEMU's are printed for reference only. */
static void test_s5_heap_section_stats(void)
{
    /* Boot-test kernels build the runtime with heap_stats
     * (runtime-kernel-test); production images do not (D2). */
    TEST_ASSERT_TRUE_MESSAGE(rust_heap_section_stats_enabled() == 1u,
        "test kernel runtime built without the heap_stats feature");
    (void)rust_heap_section_max_ns(0u, 1u);   /* reset */
    uint64_t ops0 = rust_heap_section_max_ns(2u, 0u);
    for (int i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_INT(0, rust_test_heap_alloc_free(4096u));
    }
    uint64_t ops1 = rust_heap_section_max_ns(2u, 0u);
    uint64_t a = rust_heap_section_max_ns(0u, 0u);
    uint64_t f = rust_heap_section_max_ns(1u, 1u);  /* read, then reset */
    uint64_t ops2 = rust_heap_section_max_ns(2u, 0u);
    uart_printf("[S5] heap sections: ops %lu -> %lu, max alloc %lu ns, max free %lu ns\n",
                (unsigned long)ops0, (unsigned long)ops1, (unsigned long)a,
                (unsigned long)f);
    TEST_ASSERT_TRUE_MESSAGE(ops1 >= ops0 + 128u, "heap operations not counted");
    TEST_ASSERT_TRUE_MESSAGE(ops2 < ops1, "heapmax reset did not clear the stats");
}

/* ---------- EL0 SYS_INFER while a task holds ENGINE_LOCK --------------- */

#if !defined(PLATFORM_X86_64)
extern void user_infer_smoke_main(void *arg);

static volatile int ei_locked;
static volatile int ei_rescued;
static volatile int ei_holder_done;
static volatile uint64_t ei_holder_daif_live;   /* DAIF read inside the kernel task */

/* Long enough for the EL0 task to start and block in SYS_INFER while
 * the holder keeps the lock (the DAIF comparison samples it then). */
#define EI_HOLD_MS 100u

static void ei_holder_entry(void *arg)
{
    (void)arg;
    uint64_t daif;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    ei_holder_daif_live = daif;
    rust_test_engine_lock_hold();
    ei_locked = 1;
    task_sleep_ms(EI_HOLD_MS);
    /* A no-op if the test's rescue released the lock first: the
     * Rust-side handshake lets exactly one of the two clear it (D8). */
    rust_test_engine_lock_release();
    ei_holder_done = 1;
    task_exit();
}

static bool ei_task_gone(uint32_t id)
{
    struct task *cur = task_get(id);
    return !cur || cur->id != id || cur->state == TASK_TERMINATED;
}

/* Poll (IRQs on, no sleep) for task `id` BLOCKED with its context saved
 * (on_cpu 0, load-acquire paired with the release in
 * sched_finish_switch), and return the DAIF switch_to saved for it. */
static bool ei_saved_daif_when_blocked(uint32_t id, uint32_t budget_ms, uint64_t *out,
                                       bool *masked)
{
    uint64_t poll0 = s5_now_ms();
    while (s5_now_ms() - poll0 < budget_ms && !ei_task_gone(id)) {
        struct task *cur = task_get(id);
        if (cur && cur->id == id && cur->state == TASK_BLOCKED &&
            __atomic_load_n(&cur->on_cpu, __ATOMIC_ACQUIRE) == 0u) {
            uint64_t d = cur->context.daif;
            if (cur->id == id && cur->state == TASK_BLOCKED &&
                __atomic_load_n(&cur->on_cpu, __ATOMIC_ACQUIRE) == 0u) {
                *out = d;
                *masked = task_runs_masked(cur);
                return true;
            }
        }
    }
    return false;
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
    ei_holder_daif_live = ~0ull;
    __atomic_store_n(&el0_syscall_daif_task_for_test, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&el0_syscall_daif_for_test, ~0ull, __ATOMIC_RELAXED);

    struct task *holder = s5_spawn("s5-engine-hold", ei_holder_entry, TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(holder);
    bool locked = s5_wait(&ei_locked, S5_WAIT_MS);
    TEST_ASSERT_TRUE_MESSAGE(locked, "holder never took ENGINE_LOCK");
    /* The kernel task's DAIF as switch_to saved it while it sleeps
     * (task_sleep_ms -> schedule), the same path the syscall blocks on. */
    uint64_t daif_kernel_saved = ~0ull;
    bool kernel_masked = false;
    bool kernel_seen = ei_saved_daif_when_blocked(holder->id, EI_HOLD_MS / 2u,
                                                  &daif_kernel_saved, &kernel_masked);

    struct task *u = task_create_user("s5-infer", user_infer_smoke_main, NULL,
                                      TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(u);
    uint32_t uid = u->id;
    task_set_affinity(u, S5_CPU);
    scheduler_add_task(u);

    /* S5.1439 (round 5 rule): the syscall must run with the DAIF a kernel
     * task runs with (arch.h, arch_el0_syscall_daif). Compared two ways:
     * live, read in the kernel task (ei_holder_entry) and in the syscall
     * (el0_sync_handler's boot-test hook), and as switch_to saved it
     * while each was blocked (the holder in task_sleep_ms, the EL0 task
     * in SYS_INFER's lock_yielding; it is BLOCKED only there, since
     * user_infer_smoke_main does nothing else before the syscall). */
    uint64_t daif_in_syscall = ~0ull;
    bool user_masked = false;
    bool daif_seen = ei_saved_daif_when_blocked(uid, EI_HOLD_MS, &daif_in_syscall,
                                                &user_masked);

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
        (void)rust_test_engine_lock_rescue();
        for (uint32_t ms = 0; ms < S5_WAIT_MS && !ei_task_gone(uid); ms++) {
            task_sleep_ms(1);
        }
    }
    bool holder_done = s5_wait(&ei_holder_done, S5_WAIT_MS);

    bool live_seen = __atomic_load_n(&el0_syscall_daif_task_for_test, __ATOMIC_ACQUIRE) == uid;
    uint64_t daif_syscall_live = __atomic_load_n(&el0_syscall_daif_for_test, __ATOMIC_RELAXED);
    /* The rule's value for this task (arch_el0_syscall_daif, from the
     * exception's all-masked entry DAIF and EL0's all-clear SPSR): 0x000,
     * or 0x080 when the task runs masked by design (task_runs_masked: a
     * secondary on a Pi 5 or Jetson build without SECONDARY_PREEMPT or
     * PI5_FIQ_TIMER; never on QEMU). Both tasks start on S5_CPU, so a
     * kernel task there runs masked exactly when the EL0 task does. */
    uint64_t daif_rule = arch_el0_syscall_daif(0x3C0u, 0x0u, user_masked);
    uart_printf("[S5] daif: kernel task live 0x%lx saved 0x%lx (seen=%d masked=%d); "
                "syscall live 0x%lx (seen=%d) saved 0x%lx (seen=%d masked=%d); rule 0x%lx\n",
                (unsigned long)ei_holder_daif_live, (unsigned long)daif_kernel_saved,
                kernel_seen ? 1 : 0, kernel_masked ? 1 : 0,
                (unsigned long)daif_syscall_live, live_seen ? 1 : 0,
                (unsigned long)daif_in_syscall, daif_seen ? 1 : 0, user_masked ? 1 : 0,
                (unsigned long)daif_rule);
    TEST_ASSERT_FALSE_MESSAGE(ei_rescued,
        "EL0 SYS_INFER hung on ENGINE_LOCK held by a task on its CPU (#1439)");
    TEST_ASSERT_TRUE_MESSAGE(kernel_seen, "never saw the kernel task blocked");
    TEST_ASSERT_TRUE_MESSAGE(daif_seen, "never saw the EL0 task blocked inside SYS_INFER");
    TEST_ASSERT_TRUE_MESSAGE(live_seen, "the EL0 task's syscall DAIF was not recorded");
    TEST_ASSERT_TRUE_MESSAGE(kernel_masked == user_masked,
        "the kernel task and the EL0 task on one CPU differ in task_runs_masked");
    TEST_ASSERT_TRUE_MESSAGE(daif_syscall_live == daif_rule,
        "the syscall's live DAIF is not arch_el0_syscall_daif's value (#1439)");
    TEST_ASSERT_TRUE_MESSAGE(daif_syscall_live == ei_holder_daif_live,
        "the syscall runs with a different DAIF than a kernel task (live, #1439)");
    TEST_ASSERT_TRUE_MESSAGE(daif_in_syscall == daif_kernel_saved,
        "the syscall's saved DAIF differs from a kernel task's (blocked, #1439)");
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
/* Gate (generation test): with fh_gating set, run number N (1-based)
 * waits until fh_open >= N, at most FH_GATE_MAX_MS; fh_gated is the
 * number of the run waiting at the gate. */
static volatile uint32_t fh_gating;
static volatile uint32_t fh_open;
static volatile uint32_t fh_gated;

#define FH_GATE_MAX_MS 3000u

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
    uint32_t n = ++fh_runs;
    if (!arch_irqs_enabled()) {
        fh_runs_masked++;
    }
    if (task_current() == fh_harness) {
        fh_runs_harness++;
    }
    if (fh_gating && arch_irqs_enabled()) {
        fh_gated = n;
        for (uint32_t ms = 0; ms < FH_GATE_MAX_MS && fh_gating && fh_open < n; ms++) {
            task_sleep_ms(1);
        }
        fh_gated = 0;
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

static void fh_exit_entry(void *arg)
{
    (void)arg;
    task_exit();
}

/* An unpinned task placed through the active policy's assign_cpu (one
 * external request for ai_hailo). */
static bool fh_place_unpinned(void)
{
    struct task *t = task_create("s5-hailo-req", fh_exit_entry, NULL);
    if (!t) {
        return false;
    }
    scheduler_add_task(t);
    return true;
}

/* True once task `id` has reached TASK_TERMINATED (task_exit) or its slot
 * holds another task. Only a progress signal: task_exit's state store is
 * a plain store under rq_lock, so this read orders nothing the task did
 * before it; the caller then polls the value it wants. */
static bool fh_task_exited(uint32_t id)
{
    struct task *t = task_get(id);
    return !t || t->id != id ||
           __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED;
}

static bool fh_wait_alive(bool want, uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++) {
        if (ai_policy_hailo_worker_alive_for_test() == want) {
            return true;
        }
        task_sleep_ms(1);
    }
    return ai_policy_hailo_worker_alive_for_test() == want;
}

/*
 * #1448 through the production path (critic r1 fixes 1448.1-3):
 * sched_set_policy(&sched_policy_ai_hailo) runs init with IRQs masked
 * and makes ai_hailo the policy every placement goes through.
 *   1. Quiet window (this task busy-waits with IRQs on, so it posts
 *      nothing): the worker's own poll wakes are placed without a post
 *      (self_skips > 0), and the device runs at most once per request
 *      some other task posted (+1 for a request already pending).
 *   2. External placements post requests and the device runs on them.
 *   3. A device run that straddles a re-select (init, then the old
 *      instance's shutdown) has its result dropped as stale: no decision
 *      from the earlier activation is served. Re-select keeps one worker.
 *   4. Switching away stops the worker.
 */
static void test_s5_ai_hailo_set_policy_bounded_runs(void)
{
    const struct sched_policy_ops *prev = sched_find_policy(sched_get_policy());
    TEST_ASSERT_NOT_NULL(prev);
    TEST_ASSERT_TRUE_MESSAGE(prev != &sched_policy_ai_hailo, "ai_hailo already active");

    fh_runs = 0;
    fh_runs_masked = 0;
    fh_runs_harness = 0;
    fh_harness = NULL;
    fh_gating = 0;
    fh_open = 0;
    fh_gated = 0;
    struct inference_device *old_dev = ai_policy_hailo_set_device_for_test(&fh_dev);
    ai_policy_hailo_set_model_placeholder((inference_model_handle_t)1,
                                          AI_STATE_DIM, AI_SCHED_N_ACTIONS);

    TEST_ASSERT_EQUAL_INT(0, sched_set_policy(&sched_policy_ai_hailo));
    bool started = fh_wait_alive(true, 100);
    /* D5: the worker is recognised by a live task's id. */
    struct ai_policy_hailo_test_counters cw;
    ai_policy_hailo_counters_for_test(&cw);
    struct task *wt = cw.worker_id ? task_get(cw.worker_id) : NULL;
    bool worker_id_live = wt && wt->id == cw.worker_id && wt->state != TASK_TERMINATED;

    /* 1. Quiet window. */
    struct ai_policy_hailo_test_counters c0, c1;
    ai_policy_hailo_counters_for_test(&c0);
    uint32_t r0 = fh_runs;
    uint64_t t0 = s5_now_ms();
    while (s5_now_ms() - t0 < 200u) {
        __asm__ volatile("" ::: "memory");
    }
    ai_policy_hailo_counters_for_test(&c1);
    uint32_t q_runs = fh_runs - r0;
    uint32_t q_posts = c1.posts - c0.posts;
    uint32_t q_skips = c1.self_skips - c0.self_skips;

    /* 2. External requests. */
    uint32_t r1 = fh_runs;
    bool placed = true;
    for (int i = 0; i < 5; i++) {
        placed = fh_place_unpinned() && placed;
        task_sleep_ms(5);
    }
    for (uint32_t ms = 0; ms < 200 && fh_runs == r1; ms++) {
        task_sleep_ms(1);
    }
    struct ai_policy_hailo_test_counters c2;
    ai_policy_hailo_counters_for_test(&c2);
    uint32_t e_runs = fh_runs - r1;
    uint32_t e_posts = c2.posts - c1.posts;

    /* 3. A run straddling a re-select. */
    fh_open = fh_runs;           /* the next run waits at the gate */
    fh_gating = 1;
    (void)fh_place_unpinned();
    for (uint32_t ms = 0; ms < 500 && fh_gated == 0; ms++) {
        task_sleep_ms(1);
    }
    uint32_t gated = fh_gated;

    /* 2b. Age bound (D6): the worker is held at the gate, so no newer
     * decision can be cached; once the cached one is older than the
     * bound, a placement must not be served it. */
    struct ai_policy_hailo_test_counters ca, cb;
    ai_policy_hailo_counters_for_test(&ca);
    task_sleep_ms(AI_POLICY_HAILO_ACTION_MAX_AGE_MS + 5u);
    (void)fh_place_unpinned();
    ai_policy_hailo_counters_for_test(&cb);
    uint32_t aged = cb.aged_out - ca.aged_out;

    struct ai_policy_hailo_test_counters c3, c4;
    ai_policy_hailo_counters_for_test(&c3);
    int reselect_rc = sched_set_policy(&sched_policy_ai_hailo);
    bool alive_after_reselect = ai_policy_hailo_worker_alive_for_test();
    ai_policy_hailo_counters_for_test(&c4);
    fh_open = gated;             /* release that run; any later one waits */
    struct ai_policy_hailo_test_counters c5;
    ai_policy_hailo_counters_for_test(&c5);
    for (uint32_t ms = 0; ms < 500 && c5.stale_drops == c4.stale_drops; ms++) {
        task_sleep_ms(1);
        ai_policy_hailo_counters_for_test(&c5);
    }
    fh_gating = 0;

    /* 4. Switch away. */
    int back_rc = sched_set_policy(prev);
    bool stopped = fh_wait_alive(false, 500);
    /* The worker drops ALIVE first and clears its id a few instructions
     * later (ai_hailo_worker), so "not alive" alone does not order the
     * id read after the clear: round 4's QEMU x1000 read the id in that
     * window 7 times. Wait for the worker to finish exiting, then poll
     * the id itself (an acquire load in ai_policy_hailo_counters_for_test)
     * for up to 500 ms: the worker clears it before task_exit, so it is 0
     * by then unless the clear is missing. */
    bool exited = false;
    for (uint32_t ms = 0; ms < 500 && !(exited = fh_task_exited(cw.worker_id)); ms++) {
        task_sleep_ms(1);
    }
    struct ai_policy_hailo_test_counters c6;
    ai_policy_hailo_counters_for_test(&c6);
    for (uint32_t ms = 0; ms < 500 && c6.worker_id != 0u; ms++) {
        task_sleep_ms(1);
        ai_policy_hailo_counters_for_test(&c6);
    }

    ai_policy_hailo_set_model_placeholder(INF_INVALID_HANDLE, 0, 0);
    (void)ai_policy_hailo_set_device_for_test(old_dev);

    uart_printf("[S5] ai_hailo policy: quiet runs=%u posts=%u self_skips=%u; "
                "external runs=%u posts=%u; gated run=%u gen %u->%u stale_drops %u->%u "
                "have_action=%d; masked runs=%u\n",
                (unsigned)q_runs, (unsigned)q_posts, (unsigned)q_skips,
                (unsigned)e_runs, (unsigned)e_posts, (unsigned)gated,
                (unsigned)c3.gen, (unsigned)c4.gen,
                (unsigned)c4.stale_drops, (unsigned)c5.stale_drops,
                c5.have_action ? 1 : 0, (unsigned)fh_runs_masked);
    uart_printf("[S5] ai_hailo worker id: %u live=%d, after exit %u; age bound %u ms: "
                "cached have=%d age %u ms at the gate, aged_out %u->%u\n",
                (unsigned)cw.worker_id, worker_id_live ? 1 : 0, (unsigned)c6.worker_id,
                (unsigned)AI_POLICY_HAILO_ACTION_MAX_AGE_MS, ca.have_action ? 1 : 0,
                (unsigned)cb.action_age_ms, (unsigned)ca.aged_out, (unsigned)cb.aged_out);
    TEST_ASSERT_TRUE_MESSAGE(started, "sched_set_policy(ai_hailo) started no worker");
    TEST_ASSERT_TRUE_MESSAGE(worker_id_live,
        "the worker id assign_cpu recognises is not a live task (D5)");
    TEST_ASSERT_TRUE_MESSAGE(q_skips > 0,
        "the worker's own wakes were not recognised (it would post its own requests)");
    TEST_ASSERT_TRUE_MESSAGE(q_runs <= q_posts + 1u,
        "the device ran more often than other tasks posted requests (#1448 self-trigger)");
    TEST_ASSERT_TRUE(placed);
    TEST_ASSERT_TRUE_MESSAGE(e_posts >= 5u, "unpinned placements did not post requests");
    TEST_ASSERT_TRUE_MESSAGE(e_runs > 0u, "the device never ran on an external request");
    TEST_ASSERT_TRUE_MESSAGE(gated != 0u, "no device run reached the gate");
    TEST_ASSERT_TRUE_MESSAGE(ca.have_action, "no cached decision before the age-bound check");
    TEST_ASSERT_TRUE_MESSAGE(aged >= 1u,
        "a cached decision older than AI_POLICY_HAILO_ACTION_MAX_AGE_MS was served (D6)");
    TEST_ASSERT_EQUAL_INT(0, reselect_rc);
    TEST_ASSERT_TRUE_MESSAGE(alive_after_reselect, "re-selecting ai_hailo stopped its worker");
    TEST_ASSERT_TRUE_MESSAGE(c4.gen == c3.gen + 1u, "re-select did not start a new generation");
    TEST_ASSERT_TRUE_MESSAGE(c5.stale_drops == c4.stale_drops + 1u,
        "a device result from before the re-select was not dropped");
    TEST_ASSERT_FALSE_MESSAGE(c5.have_action,
        "a decision from the previous activation is served after re-select");
    TEST_ASSERT_EQUAL_INT(0, back_rc);
    TEST_ASSERT_TRUE_MESSAGE(stopped, "the worker did not exit after switching away");
    TEST_ASSERT_TRUE_MESSAGE(exited, "the worker task never finished exiting");
    TEST_ASSERT_TRUE_MESSAGE(c6.worker_id == 0u,
        "the exited worker's id is still recognised as the worker (D5)");
    TEST_ASSERT_TRUE_MESSAGE(fh_runs_masked == 0, "the device ran with IRQs masked");
}
#endif /* CONFIG_AI_SCHEDULER */

#endif /* ENABLE_BOOT_TESTS */

/* ---------- DAIF an EL0 syscall runs with (D3) -------------------------- */

#if !defined(PLATFORM_X86_64)
/* arch_el0_syscall_daif, both branches: an unmasked task takes all four
 * DAIF bits from SPSR (the task's EL0 state); a task that runs masked by
 * design takes D, A and F from SPSR and keeps the exception's I mask. */
static void test_s5_el0_syscall_daif(void)
{
    const uint64_t entry = 0x3C0u;          /* D A I F all masked */
    /* Unmasked task. */
    TEST_ASSERT_TRUE_MESSAGE(arch_el0_syscall_daif(entry, 0x0u, false) == (uint64_t)0x000u,
        "EL0t SPSR (all clear) must give an unmasked kernel task's DAIF 0x000 (#1439)");
    TEST_ASSERT_TRUE_MESSAGE(arch_el0_syscall_daif(entry, 0x80u, false) == (uint64_t)0x080u,
        "SPSR.I not kept");
    TEST_ASSERT_TRUE_MESSAGE(arch_el0_syscall_daif(entry, 0x40u, false) == (uint64_t)0x040u,
        "SPSR.F not kept");
    TEST_ASSERT_TRUE_MESSAGE(arch_el0_syscall_daif(0x0u, 0x3C0u, false) == (uint64_t)0x3C0u,
        "D A I F not all taken from SPSR");
    /* SPSR bits outside DAIF (mode, NZCV) never reach DAIF. */
    TEST_ASSERT_TRUE_MESSAGE(arch_el0_syscall_daif(entry, 0xF000000Fu, false) == (uint64_t)0x000u,
        "non-DAIF SPSR bits leaked into DAIF");
    /* Task that runs masked by design (task_runs_masked). */
    TEST_ASSERT_TRUE_MESSAGE(arch_el0_syscall_daif(entry, 0x0u, true) == (uint64_t)0x080u,
        "a masked task's syscall must get a masked kernel task's DAIF 0x080 (#1439)");
    TEST_ASSERT_TRUE_MESSAGE(arch_el0_syscall_daif(entry, 0x40u, true) == (uint64_t)0x0C0u,
        "masked task: SPSR.F not kept");
    TEST_ASSERT_TRUE_MESSAGE(arch_el0_syscall_daif(0x0u, 0x3C0u, true) == (uint64_t)0x340u,
        "masked task: D A F not taken from SPSR, or I taken from it");
    TEST_ASSERT_TRUE_MESSAGE(arch_el0_syscall_daif(entry, 0xF000000Fu, true) == (uint64_t)0x080u,
        "masked task: non-DAIF SPSR bits leaked into DAIF");
}
#endif /* !PLATFORM_X86_64 */

/* ---------- no tick inside a spin_lock_irqsave section ----------------- */

static DEFINE_SPINLOCK(s5_tick_lock);

#define TK_HOLD_MS 50u   /* 5 ticks at 100 Hz */

static void test_s5_irqsave_section_blocks_tick(void)
{
    /* The tick does run on this CPU with IRQs (and FIQs) open. */
    uint32_t cpu = cpu_id();
    uint64_t open0 = sched_diag[cpu].tick;
    uint32_t fiq0 = sched_diag[cpu].fiq_tick;
    uint64_t t0 = s5_now_ms();
    while (s5_now_ms() - t0 < TK_HOLD_MS && cpu_id() == cpu) {
        __asm__ volatile("" ::: "memory");
    }
    bool ticks_open = cpu_id() == cpu && sched_diag[cpu].tick != open0;
    /* How the tick arrived while open (#1440): timer PPIs taken through
     * el1_fiq_handler (counted on PI5_FIQ_TIMER builds only; 0 elsewhere)
     * against all ticks. */
    uint32_t fiq_open = sched_diag[cpu].fiq_tick - fiq0;
    uint32_t ticks_open_n = (uint32_t)(sched_diag[cpu].tick - open0);

    irq_flags_t f = spin_lock_irqsave(&s5_tick_lock);
    cpu = cpu_id();
    uint64_t before = sched_diag[cpu].tick;
    t0 = s5_now_ms();
    while (s5_now_ms() - t0 < TK_HOLD_MS) {
        __asm__ volatile("" ::: "memory");
    }
    uint64_t after = sched_diag[cpu].tick;
    spin_unlock_irqrestore(&s5_tick_lock, f);

    uart_printf("[S5] tick: cpu %u ticks while open=%d (%u, %u of them via FIQ), "
                "inside irqsave %lu -> %lu\n",
                (unsigned)cpu, ticks_open ? 1 : 0, (unsigned)ticks_open_n,
                (unsigned)fiq_open, (unsigned long)before, (unsigned long)after);
    uart_printf("[S5] tick: timer FIQs since boot per CPU:");
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        uart_printf(" cpu%u=%u/%u", (unsigned)c, (unsigned)sched_diag[c].fiq_tick,
                    (unsigned)sched_diag[c].tick);
    }
    uart_printf("\n");
    TEST_ASSERT_TRUE_MESSAGE(ticks_open, "no tick on this CPU with interrupts open");
    TEST_ASSERT_TRUE_MESSAGE(before == after,
        "a timer tick ran inside a spin_lock_irqsave section (#1440)");
}

int test_suite_s5_l6(void)
{
    UNITY_BEGIN();
#if !defined(PLATFORM_X86_64)
    RUN_TEST(test_s5_el0_syscall_daif);
#endif
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_s5_heap_holder_high_waiter_same_cpu);
    RUN_TEST(test_s5_heap_holder_masked_waiter_same_cpu);
    RUN_TEST(test_s5_heap_section_stats);
#if !defined(PLATFORM_X86_64)
    RUN_TEST(test_s5_syscall_infer_with_engine_lock_held);
#endif
    RUN_TEST(test_s5_lua_subscribe_oom_releases_lock);
#ifdef CONFIG_AI_SCHEDULER
    RUN_TEST(test_s5_ai_hailo_assign_cpu_never_runs_device);
    RUN_TEST(test_s5_ai_hailo_set_policy_bounded_runs);
#endif
#endif /* ENABLE_BOOT_TESTS */
    RUN_TEST(test_s5_irqsave_section_blocks_tick);
    return UNITY_END();
}
