/*
 * test_kill_latch.c - a killed task leaves no slot or running flag taken
 * (#1869, #1871)
 *
 * A kill ends a task without running the rest of its code, so what only the
 * task's own end gives back stayed taken until a reboot: a model preload slot
 * ("loading" for good; four kills used them all up), the running flags of the
 * `nvgpu cold race`, `nvgpu oplib vmrace` and `thermal log` tasks (bg_task.h)
 * and that of the echo component. The tests kill such a task before its first
 * run, asleep and running, and expect the next start to work.
 *
 * The preload tests also pin the slot's states and tickets (model_preload.h):
 * a waiter gets the load it asked for or is told that it is gone, never
 * another model's index; one load per model at a time; and paths are compared
 * whole. model_preload_hold_for_test() stops a preload task where a test
 * needs it.
 */

#include "unity.h"
#include "test_harness.h"

#if defined(ENABLE_BOOT_TESTS)

#include "test_wait.h"
#include "bg_task.h"
#include "component.h"
#include "kill_defer.h"
#include "model_preload.h"
#include "pmm.h"
#include "sched.h"
#include "shell.h"
#include "slm_ffi.h"
#include "smp.h"
#include "task.h"
#include "timer.h"
#include "uart.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* models/test/mnist.onnx (mnist_gpu_embed.S) */
extern const uint8_t mnist_onnx_start[];
extern const uint8_t mnist_onnx_end[];

#define EXPECT_EQUAL(expected, actual, msg) \
    TEST_ASSERT_TRUE_MESSAGE((expected) == (actual), msg)

static struct task *find_task(const char *name)
{
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *t = task_slot(i);
        if (t && t->id != 0 && t->state != TASK_TERMINATED && strcmp(t->name, name) == 0) {
            return t;
        }
    }
    return NULL;
}

#define NOT_THERE   -99     /* no TASK_KILL_* value */

static int kill_named(const char *name)
{
    struct task *t = find_task(name);
    return t ? task_kill_deferring(t, t->generation) : NOT_THERE;
}

/* ---- bg_task ---- */

static struct bg_task bt;
static volatile uint32_t bt_runs;       /* task starts */
static volatile bool bt_release;
static volatile bool bt_ended;
static uint32_t bt_prepared;

static void bt_prepare(void)
{
    bt_prepared++;
}

static void bt_sleeper(void *arg)
{
    (void)arg;
    __atomic_fetch_add(&bt_runs, 1u, __ATOMIC_RELEASE);
    while (!bg_task_stopping(&bt)) {
        task_sleep_ms(1);
    }
    bg_task_end(&bt);
}

static void bt_spinner(void *arg)
{
    (void)arg;
    __atomic_fetch_add(&bt_runs, 1u, __ATOMIC_RELEASE);
    while (!bg_task_stopping(&bt)) {
        yield();
    }
    bg_task_end(&bt);
}

/* Ends its use of `bt` and lives on until bt_release. */
static void bt_lingerer(void *arg)
{
    (void)arg;
    bg_task_end(&bt);
    bt_ended = true;
    while (!bt_release) {
        task_sleep_ms(1);
    }
}

/* Returns without a word to `bt`. */
static void bt_returner(void *arg)
{
    (void)arg;
}

static bool bt_is_idle(void *ctx)
{
    (void)ctx;
    return !bg_task_active(&bt);
}

static void expect_bt_idle(const char *msg)
{
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("bg_task idle", bt_is_idle, NULL,
                                             TEST_WAIT_S(3)) >= 0, msg);
}

static uint32_t other_cpu(void)
{
    return cpu_count > 1u ? 1u : 0u;
}

static void bt_kill_started(task_entry_t entry, const char *msg)
{
    for (uint32_t i = 0; i < 3u; i++) {
        bt_runs = 0;
        TEST_ASSERT_EQUAL_INT(BG_OK, bg_task_launch(&bt, "bg_test", entry, NULL, other_cpu(),
                                                    NULL));
        TEST_ASSERT_TRUE(test_wait_u32_nonzero("bg_test runs", &bt_runs, TEST_WAIT_S(3)) >= 0);
        TEST_ASSERT_EQUAL_INT(BG_BUSY, bg_task_launch(&bt, "bg_test", entry, NULL, other_cpu(),
                                                      NULL));
        TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_named("bg_test"));
        expect_bt_idle(msg);
    }
}

static void test_bg_kill_sleeping(void)
{
    bt_kill_started(bt_sleeper, "a task killed asleep left its state taken (#1871)");
}

static void test_bg_kill_running(void)
{
    bt_kill_started(bt_spinner, "a task killed running left its state taken (#1871)");
}

/* Killed before its first run: queued on this CPU behind this task. */
static void test_bg_kill_never_ran(void)
{
    bt_runs = 0;
    irq_flags_t flags = irq_save();
    int rc = bg_task_launch(&bt, "bg_test", bt_sleeper, NULL, cpu_id(), NULL);
    struct task *t = find_task("bg_test");
    int killed = t ? task_kill(t, t->generation) : NOT_THERE;
    irq_restore(flags);
    TEST_ASSERT_EQUAL_INT(BG_OK, rc);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, killed);
    TEST_ASSERT_EQUAL_UINT32(0u, bt_runs);
    expect_bt_idle("a task killed before it ran left its state taken (#1871)");
}

static void test_bg_plain_return(void)
{
    TEST_ASSERT_EQUAL_INT(BG_OK, bg_task_launch(&bt, "bg_test", bt_returner, NULL, other_cpu(),
                                                NULL));
    expect_bt_idle("a task that returned left its state taken");
}

static void test_bg_stop_and_resume(void)
{
    TEST_ASSERT_FALSE(bg_task_resume(&bt));
    bg_task_stop(&bt);                          /* none runs: nothing */
    TEST_ASSERT_FALSE(bg_task_active(&bt));

    bt_prepared = 0;
    TEST_ASSERT_EQUAL_INT(BG_OK, bg_task_launch(&bt, "bg_test", bt_sleeper, NULL, other_cpu(),
                                                bt_prepare));
    TEST_ASSERT_EQUAL_INT(BG_BUSY, bg_task_launch(&bt, "bg_test", bt_sleeper, NULL, other_cpu(),
                                                  bt_prepare));
    EXPECT_EQUAL(1u, bt_prepared, "a refused launch reset the running one");
    TEST_ASSERT_TRUE(bg_task_resume(&bt));      /* runs already */
    bg_task_stop(&bt);
    expect_bt_idle("a stopped task did not end");
}

static uint32_t rs_step;        /* release on each step, acquire to see it */
static bool rs_first_end;
static bool rs_second_end;

static uint32_t rs_at(void)
{
    return __atomic_load_n(&rs_step, __ATOMIC_ACQUIRE);
}

static void rs_go(uint32_t step)
{
    __atomic_store_n(&rs_step, step, __ATOMIC_RELEASE);
}

/* Asked to end and then not: end_if_stopping must say no, then yes. */
static void rs_entry(void *arg)
{
    (void)arg;
    while (rs_at() == 0u) {
        task_sleep_ms(1);
    }
    rs_first_end = bg_task_end_if_stopping(&bt);
    rs_go(2u);
    while (rs_at() == 2u) {
        task_sleep_ms(1);
    }
    rs_second_end = bg_task_end_if_stopping(&bt);
    rs_go(4u);
}

static bool rs_step_reached(void *ctx)
{
    return rs_at() >= *(const uint32_t *)ctx;
}

static void test_bg_stop_taken_back(void)
{
    uint32_t want = 2u;
    rs_go(0u);
    TEST_ASSERT_EQUAL_INT(BG_OK, bg_task_launch(&bt, "bg_test", rs_entry, NULL, other_cpu(),
                                                NULL));
    bg_task_stop(&bt);
    const bool resumed = bg_task_resume(&bt);
    rs_go(1u);
    TEST_ASSERT_TRUE(test_wait_until("first end", rs_step_reached, &want, TEST_WAIT_S(3)) >= 0);
    const bool active = bg_task_active(&bt);
    bg_task_stop(&bt);
    rs_go(3u);
    want = 4u;
    TEST_ASSERT_TRUE(test_wait_until("second end", rs_step_reached, &want, TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_TRUE(resumed);
    TEST_ASSERT_FALSE_MESSAGE(rs_first_end, "the task ended although its stop was taken back");
    TEST_ASSERT_TRUE(active);
    TEST_ASSERT_TRUE(rs_second_end);
    TEST_ASSERT_FALSE(bg_task_active(&bt));
}

/* A task that ended may be reclaimed after the next one started: that must
 * not make the next one's state idle. */
static void test_bg_late_reclaim(void)
{
    bt_release = false;
    bt_ended = false;
    TEST_ASSERT_EQUAL_INT(BG_OK, bg_task_launch(&bt, "bg_old", bt_lingerer, NULL, other_cpu(),
                                                NULL));
    TEST_ASSERT_TRUE(test_wait_flag("bg_old ended", &bt_ended, TEST_WAIT_S(3)) >= 0);
    EXPECT_EQUAL(BG_OK, bg_task_launch(&bt, "bg_new", bt_sleeper, NULL,
                                                        other_cpu(), NULL),
                                  "an ended task still holds the state");
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_named("bg_old"));
    task_sleep_ms(20);
    const bool active = bg_task_active(&bt);
    bg_task_stop(&bt);
    expect_bt_idle("bg_new did not end");
    TEST_ASSERT_TRUE_MESSAGE(active, "an ended task's cleanup freed the next one's state");
}

static void test_bg_no_cpu(void)
{
    TEST_ASSERT_EQUAL_INT(BG_NO_CPU, bg_task_launch(&bt, "bg_test", bt_sleeper, NULL, MAX_CPUS,
                                                    NULL));
    TEST_ASSERT_FALSE_MESSAGE(bg_task_active(&bt), "a failed start left its state taken");
}

/* The killer runs the dead task's cleanup. Killed while it does, it must
 * finish that first: what the cleanup releases has no other owner. */
static uint32_t kk_cleanup;     /* 1: begun, 2: done */

static void kk_slow_cleanup(void *arg)
{
    (void)arg;
    __atomic_store_n(&kk_cleanup, 1u, __ATOMIC_RELEASE);
    timer_busy_wait_us(60000u);         /* some ticks: time to be preempted */
    __atomic_store_n(&kk_cleanup, 2u, __ATOMIC_RELEASE);
}

static void kk_victim(void *arg)
{
    (void)arg;
    for (;;) {
        task_sleep_ms(1);
    }
}

static void kk_killer(void *arg)
{
    (void)arg;
    (void)kill_named("kk_victim");
}

static bool kk_reached(void *ctx)
{
    return __atomic_load_n(&kk_cleanup, __ATOMIC_ACQUIRE) >= *(const uint32_t *)ctx;
}

static void test_killed_killer_finishes_the_cleanup(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    __atomic_store_n(&kk_cleanup, 0u, __ATOMIC_RELEASE);
    struct task *v = task_create("kk_victim", kk_victim, NULL);
    TEST_ASSERT_NOT_NULL(v);
    task_set_cleanup(v, kk_slow_cleanup, NULL);
    TEST_ASSERT_EQUAL_INT(0, scheduler_add_task(v));
    task_sleep_ms(5);
    struct task *k = task_create("kk_killer", kk_killer, NULL);
    TEST_ASSERT_NOT_NULL(k);
    k->cpu_affinity = 1u;
    const uint32_t gen = k->generation;
    TEST_ASSERT_EQUAL_INT(0, scheduler_add_task_to_cpu(k, 1u));
    uint32_t want = 1u;
    TEST_ASSERT_TRUE(test_wait_until("cleanup begun", kk_reached, &want, TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill_deferring(k, gen));
    want = 2u;
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("cleanup done", kk_reached, &want,
                                             TEST_WAIT_S(1)) >= 0,
                             "a killed killer dropped the cleanup of its victim (#1871)");
}

/* The `nvgpu cold race` command itself. Without a GPU its rounds only count
 * errors; the flag is the same. */
#if defined(PLATFORM_JETSON_ORIN_NANO)
static void test_gpu_race_after_kill(void)
{
    for (uint32_t i = 0; i < 2u; i++) {
        EXPECT_EQUAL(0, shell_execute("nvgpu cold race 1000000"),
                                      "`nvgpu cold race` refused after a kill (#1871)");
        TEST_ASSERT_EQUAL_INT(-1, shell_execute("nvgpu cold race 1000000"));
        task_sleep_ms(5);
        const int rc = kill_named("gpu_race");
        TEST_ASSERT_TRUE(rc == TASK_KILL_OK || rc == TASK_KILL_FORCED);
        task_sleep_ms(20);              /* the reaper may have run the cleanup */
    }
}
#endif

#if defined(PLATFORM_JETSON_ORIN_NANO) || defined(PLATFORM_RASPI5)
static void test_thermal_log_after_kill(void)
{
    for (uint32_t i = 0; i < 2u; i++) {
        TEST_ASSERT_EQUAL_INT(0, shell_execute("thermal log 1000"));
        task_sleep_ms(20);
        TEST_ASSERT_NOT_NULL_MESSAGE(find_task("thermal_log"),
                                     "`thermal log` started nothing after a kill (#1871)");
        TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_named("thermal_log"));
        task_sleep_ms(20);
    }
}
#endif

/* ---- Model preload ---- */

#define LONG_A  "/mnt/files/kill-latch-a-rather-long-name-1.onnx"
#define LONG_B  "/mnt/files/kill-latch-a-rather-long-name-2.onnx"
_Static_assert(sizeof(LONG_A) > 32, "longer than the registry's names");

static void unload_mnist(void)
{
    int idx = rust_model_find("mnist");
    if (idx >= 0) {
        (void)rust_model_unload((uint32_t)idx);
    }
}

static bool preload_slot_of(uint64_t ticket, struct model_preload_info *info, int *slot)
{
    for (int i = 0; model_preload_get(i, info); i++) {
        if (info->ticket == ticket) {
            *slot = i;
            return true;
        }
    }
    return false;
}

static int kill_preload(uint64_t ticket)
{
    static struct model_preload_info info;
    int slot = 0;
    char name[16];
    if (!preload_slot_of(ticket, &info, &slot)) {
        return NOT_THERE;
    }
    uart_snprintf(name, sizeof(name), "preload_%d", slot);
    return kill_named(name);
}

static bool preload_is_held(void *ctx)
{
    return model_preload_held_for_test() >= *(const uint32_t *)ctx;
}

static void wait_held(uint32_t n)
{
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("preload held", preload_is_held, &n,
                                             TEST_WAIT_S(3)) >= 0,
                             "the preload task did not come to the hold");
}

/* Five kills with four slots: each frees its slot, and the next load runs. */
static void test_preload_kills_free_the_slots(void)
{
    unload_mnist();
    uint64_t ticket = 0;
    for (uint32_t i = 0; i < MODEL_PRELOAD_MAX + 1u; i++) {
        model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
        EXPECT_EQUAL(MODEL_PRELOAD_STARTED,
                                      model_preload_start("mnist", &ticket),
                                      "killed preloads used up the slots (#1869)");
        wait_held(1u);
        TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_WAIT_TIMEOUT, model_preload_wait_ticket(ticket, 1u));
        TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_preload(ticket));
        EXPECT_EQUAL(MODEL_PRELOAD_WAIT_FAILED,
                                      model_preload_wait_ticket(ticket, 3000u),
                                      "a killed preload is still loading (#1869)");
    }
    TEST_ASSERT_EQUAL_INT(0, shell_execute("model preload-status"));
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &ticket));
    const int idx = model_preload_wait_ticket(ticket, 5000u);
    TEST_ASSERT_TRUE(idx >= 0);
    TEST_ASSERT_EQUAL_INT(idx, rust_model_find("mnist"));
}

/* A result stays with its ticket until every older one is gone, and an old
 * ticket never gets a later load's result. */
static void test_preload_ticket_names_one_load(void)
{
    uint64_t first = 0, last = 0;
    unload_mnist();
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &first));
    const int idx = model_preload_wait_ticket(first, 5000u);
    TEST_ASSERT_TRUE(idx >= 0);
    for (uint32_t i = 0; i < MODEL_PRELOAD_MAX; i++) {
        EXPECT_EQUAL(idx, model_preload_wait_ticket(first, 0u),
                                      "a newer preload took the slot of the latest result");
        unload_mnist();
        TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &last));
        TEST_ASSERT_TRUE(last != first);
        TEST_ASSERT_TRUE(model_preload_wait_ticket(last, 5000u) >= 0);
    }
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_REUSED, model_preload_wait_ticket(first, 0u),
                                  "a waiter got the result of another load (#1869)");
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_WAIT_REUSED, model_preload_wait_ticket(0u, 0u));
}

static void test_preload_one_load_per_model(void)
{
    uint64_t a = 0, b = 0;
    unload_mnist();
    const uint32_t before = rust_model_count();
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &a));
    EXPECT_EQUAL(MODEL_PRELOAD_JOINED, model_preload_start("mnist", &b),
                                  "a model that is loading was started again (#1869)");
    TEST_ASSERT_TRUE(a == b);
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    TEST_ASSERT_TRUE(model_preload_wait_ticket(b, 5000u) >= 0);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_LOADED, model_preload_start("mnist", &b));
    TEST_ASSERT_EQUAL_UINT32(before + 1u, rust_model_count());
}

/* Two starters on two CPUs, again and again: always one load. */
static volatile uint32_t st_round;
static volatile uint32_t st_done;
static volatile int st_rc;
static volatile uint64_t st_ticket;
#define ST_ROUNDS 50u

static void st_entry(void *arg)
{
    (void)arg;
    for (uint32_t r = 1u; r <= ST_ROUNDS; r++) {
        while (__atomic_load_n(&st_round, __ATOMIC_ACQUIRE) < r) {
            yield();
        }
        uint64_t t = 0;
        st_rc = model_preload_start("mnist", &t);
        st_ticket = t;
        __atomic_store_n(&st_done, r, __ATOMIC_RELEASE);
    }
}

static bool st_is_done(void *ctx)
{
    return __atomic_load_n(&st_done, __ATOMIC_ACQUIRE) >= *(const uint32_t *)ctx;
}

static void test_preload_two_starters(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    st_round = 0;
    st_done = 0;
    struct task *t = task_create("preload_st", st_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    t->cpu_affinity = 1u;
    TEST_ASSERT_EQUAL_INT(0, scheduler_add_task_to_cpu(t, 1u));
    uint32_t bad = 0;
    for (uint32_t r = 1u; r <= ST_ROUNDS; r++) {
        unload_mnist();
        model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
        uint64_t mine = 0;
        __atomic_store_n(&st_round, r, __ATOMIC_RELEASE);
        const int rc = model_preload_start("mnist", &mine);
        const bool done = test_wait_until("other starter", st_is_done, &r, TEST_WAIT_S(3)) >= 0;
        if (!done || rc + st_rc != MODEL_PRELOAD_STARTED + MODEL_PRELOAD_JOINED ||
            mine != st_ticket) {
            bad++;
        }
        model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
        if (model_preload_wait_ticket(mine, 5000u) < 0) {
            bad++;
        }
        if (!done) {
            break;
        }
    }
    __atomic_store_n(&st_round, ST_ROUNDS, __ATOMIC_RELEASE);
    TEST_ASSERT_EQUAL_UINT32(0u, bad);
}

/* Two paths longer than the registry's names that differ after 31
 * characters: two loads, each found by its own name. */
static void test_preload_long_names(void)
{
    if (shell_execute("write " LONG_A " not-a-model") != 0 ||
        shell_execute("write " LONG_B " not-a-model") != 0) {
        TEST_IGNORE_MESSAGE("no /mnt/files here");
    }
    uint64_t a = 0, b = 0;
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
    const int rc_a = model_preload_start(LONG_A, &a);
    const int wait_b = model_preload_wait(LONG_B, 1u);
    const int rc_b = model_preload_start(LONG_B, &b);
    const int wait_a = model_preload_wait(LONG_A, 1u);
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    const int end_a = model_preload_wait_ticket(a, 5000u);
    const int end_b = model_preload_wait_ticket(b, 5000u);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, rc_a);
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_NONE, wait_b,
                                  "a wait found the load of another path");
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, rc_b);
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_TIMEOUT, wait_a,
                                  "a long name was not found while it loads (#1869)");
    TEST_ASSERT_TRUE(a != b);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_WAIT_FAILED, end_a);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_WAIT_FAILED, end_b);
}

static bool pages_are_back(void *ctx)
{
    return pmm_get_free_pages() >= *(const size_t *)ctx;
}

/* A model known by one long path is not found under another that is alike in
 * the 31 characters the registry shows. */
static void test_preload_long_name_is_not_the_other_model(void)
{
    if (shell_execute("write " LONG_B " not-a-model") != 0) {
        TEST_IGNORE_MESSAGE("no /mnt/files here");
    }
    const int a = rust_model_load(LONG_A, mnist_onnx_start,
                                  (size_t)(mnist_onnx_end - mnist_onnx_start));
    uint64_t ticket = 0;
    const int found_a = model_preload_wait(LONG_A, 0u);
    const int found_b = model_preload_wait(LONG_B, 0u);
    const int rc_a = model_preload_start(LONG_A, &ticket);
    const int rc_b = model_preload_start(LONG_B, &ticket);
    const int end_b = model_preload_wait_ticket(ticket, 5000u);
    if (a >= 0) {
        (void)rust_model_unload((uint32_t)a);
    }
    TEST_ASSERT_TRUE(a >= 0);
    TEST_ASSERT_EQUAL_INT(a, found_a);
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_NONE, found_b, "a wait returned another model's index (#1869)");
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_LOADED, rc_a);
    EXPECT_EQUAL(MODEL_PRELOAD_STARTED, rc_b, "another model counted as this one (#1869)");
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_WAIT_FAILED, end_b);
}

static void kill_with_buffer(enum model_preload_hold hold, int want_rc)
{
    uint64_t ticket = 0;
    /* Once unheld, so that what the first load of a file keeps is counted. */
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start(LONG_A, &ticket));
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_WAIT_FAILED, model_preload_wait_ticket(ticket, 5000u));
    task_sleep_ms(50);
    size_t pages = pmm_get_free_pages();
    model_preload_hold_for_test(hold);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start(LONG_A, &ticket));
    wait_held(1u);
    TEST_ASSERT_TRUE(pmm_get_free_pages() < pages);
    const int rc = kill_preload(ticket);
    const int wait_after_kill = model_preload_wait_ticket(ticket, 0u);
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_WAIT_FAILED, model_preload_wait_ticket(ticket, 3000u));
    TEST_ASSERT_EQUAL_INT(want_rc, rc);
    TEST_ASSERT_EQUAL_INT(want_rc == TASK_KILL_PENDING ? MODEL_PRELOAD_WAIT_TIMEOUT
                                                       : MODEL_PRELOAD_WAIT_FAILED,
                          wait_after_kill);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("preload pages back", pages_are_back, &pages,
                                             TEST_WAIT_S(3)) >= 0,
                             "a killed preload kept its file buffer (#1869)");
}

/* Killed with the file in memory: the kill waits for the load to stop. Out of
 * time, it gives up and does not use force, which would keep the buffer and
 * whatever lock the load holds; the task ends when the load does. */
static void test_preload_kill_frees_the_buffer(void)
{
    if (shell_execute("write " LONG_A " not-a-model") != 0) {
        TEST_IGNORE_MESSAGE("no /mnt/files here");
    }
    kill_with_buffer(MODEL_PRELOAD_HOLD_BUFFER, TASK_KILL_OK);
    kill_defer_set_wait_ms_for_test(20u);
    kill_with_buffer(MODEL_PRELOAD_HOLD_STUCK, TASK_KILL_PENDING);
}

/* ---- Components (not on x86-64) ---- */

#if !defined(PLATFORM_X86_64)
/* A component whose model is still loading after its 2 s wait must not load
 * it a second time. */
static void test_component_does_not_load_twice(void)
{
    uint64_t ticket = 0;
    unload_mnist();
    const uint32_t before = rust_model_count();
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &ticket));
    const int comp = component_run("digit_classifier");
    const uint32_t meanwhile = rust_model_count();
    task_sleep_ms(100);                 /* it ends: no model */
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    const int idx = model_preload_wait_ticket(ticket, 5000u);
    const uint32_t after = rust_model_count();
    TEST_ASSERT_TRUE(comp >= 0);
    EXPECT_EQUAL(before, meanwhile,
                                     "a wait that timed out started a second load (#1869)");
    TEST_ASSERT_TRUE(idx >= 0);
    TEST_ASSERT_EQUAL_UINT32(before + 1u, after);
}

/* `component send` as the shell runs it: the sender yields until the answer
 * comes, so it must not run above the echo task's IDLE priority. */
static int send_echo(void)
{
    struct task *self = task_current();
    const uint8_t prio = self->priority;
    task_set_priority(self, TASK_PRIORITY_IDLE);
    const int rc = shell_execute("component send hello");
    task_set_priority(self, prio);
    return rc;
}

/* Against a killed echo task a message must be refused at once, not after the
 * 5 s wait for an answer, and a new one must answer. */
static void test_echo_after_kill(void)
{
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    TEST_ASSERT_EQUAL_INT(0, send_echo());
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_named("echo"));
    task_sleep_ms(20);
    const uint64_t t0 = timer_get_count();
    const int rc = send_echo();
    const uint64_t ms = (timer_get_count() - t0) * 1000u / timer_get_frequency();
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_TRUE_MESSAGE(ms < 2000u, "a killed echo task still counts as running (#1871)");

    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    TEST_ASSERT_EQUAL_INT(0, send_echo());
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_named("echo"));
}
#endif

/* ---- Suite ---- */

/* A failed test must not leave a task or a hold to the next one. */
static void clean_up_after_test(void)
{
    static const char *const names[] = {
        "bg_test", "bg_old", "bg_new", "gpu_race", "preload_st", "echo", "thermal_log",
        "kk_killer", "kk_victim",
    };
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    kill_defer_set_wait_ms_for_test(0u);
    bt_release = true;
    for (uint32_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        struct task *t = find_task(names[i]);
        if (t) {
            (void)task_kill_deferring(t, t->generation);
        }
    }
    task_sleep_ms(20);
    unload_mnist();
    struct vfs_entry_info finfo;
    if (vfs_stat_path(LONG_A, &finfo) == 0) {
        (void)shell_execute("rm " LONG_A);
    }
    if (vfs_stat_path(LONG_B, &finfo) == 0) {
        (void)shell_execute("rm " LONG_B);
    }
}

#define RUN_LATCH_TEST(fn) \
    do { \
        RUN_TEST(fn); \
        clean_up_after_test(); \
    } while (0)

int test_suite_kill_latch(void)
{
    UnityBegin("Killed tasks leave no slot or running flag taken (#1869, #1871)");

    RUN_LATCH_TEST(test_bg_kill_sleeping);
    RUN_LATCH_TEST(test_bg_kill_running);
    RUN_LATCH_TEST(test_bg_kill_never_ran);
    RUN_LATCH_TEST(test_bg_plain_return);
    RUN_LATCH_TEST(test_bg_stop_and_resume);
    RUN_LATCH_TEST(test_bg_stop_taken_back);
    RUN_LATCH_TEST(test_bg_late_reclaim);
    RUN_LATCH_TEST(test_bg_no_cpu);
    RUN_LATCH_TEST(test_killed_killer_finishes_the_cleanup);
#if defined(PLATFORM_JETSON_ORIN_NANO)
    RUN_LATCH_TEST(test_gpu_race_after_kill);
#endif
#if defined(PLATFORM_JETSON_ORIN_NANO) || defined(PLATFORM_RASPI5)
    RUN_LATCH_TEST(test_thermal_log_after_kill);
#endif
    RUN_LATCH_TEST(test_preload_kills_free_the_slots);
    RUN_LATCH_TEST(test_preload_ticket_names_one_load);
    RUN_LATCH_TEST(test_preload_one_load_per_model);
    RUN_LATCH_TEST(test_preload_two_starters);
    RUN_LATCH_TEST(test_preload_long_names);
    RUN_LATCH_TEST(test_preload_long_name_is_not_the_other_model);
    RUN_LATCH_TEST(test_preload_kill_frees_the_buffer);
#if !defined(PLATFORM_X86_64)
    RUN_LATCH_TEST(test_component_does_not_load_twice);
    RUN_LATCH_TEST(test_echo_after_kill);
#endif
    return (int)UnityEnd();
}

#endif /* ENABLE_BOOT_TESTS */
