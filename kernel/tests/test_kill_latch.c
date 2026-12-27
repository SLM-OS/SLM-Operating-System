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
#include "littlefs_slm.h"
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
    __atomic_store_n(&bt_ended, true, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&bt_release, __ATOMIC_ACQUIRE)) {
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
    __atomic_store_n(&bt_release, false, __ATOMIC_RELEASE);
    __atomic_store_n(&bt_ended, false, __ATOMIC_RELEASE);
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
    TEST_ASSERT_TRUE_MESSAGE(active, "an ended task's reclaim freed the next one's state");
}

/* ---- A task slot that is used again while it is looked at ---- */

static struct task *ru_old;
static struct task *ru_new;

static void ru_entry(void *arg)
{
    (void)arg;
}

/* Neither task is ever queued. */
static void ru_drop(struct task *t)
{
    if (t) {
        scheduler_terminate_task(t);
        task_destroy(t);
    }
}

/* The next task_create() takes the slot that was freed, if no lower one is
 * free: true if so. */
static bool ru_reuse_slot(void)
{
    ru_drop(ru_old);
    ru_new = task_create("ru_new", ru_entry, NULL);
    return ru_new == ru_old;
}

static bool ru_reused;

static void ru_reuse_hook(void)
{
    ru_reused = ru_reuse_slot();
}

/* A slot that is reclaimed and used again between the two looks at it: the
 * new task's state with the old one's generation would be a live task. */
static void test_gone_when_the_slot_is_reused(void)
{
    ru_reused = false;
    ru_new = NULL;
    ru_old = task_create("ru_old", ru_entry, NULL);
    TEST_ASSERT_NOT_NULL(ru_old);
    const uint64_t token = kill_defer_token_of(ru_old);
    const bool before = kill_defer_task_gone(token);
    kill_defer_gone_hook_for_test(ru_reuse_hook);
    const bool gone = kill_defer_task_gone(token);
    kill_defer_gone_hook_for_test(NULL);
    ru_drop(ru_new);
    TEST_ASSERT_FALSE(before);
    TEST_ASSERT_TRUE_MESSAGE(ru_reused, "the test needs the same slot again");
    TEST_ASSERT_TRUE_MESSAGE(gone, "a reclaimed task counts as alive (#1871)");
}

/* BG_RUNNING to BG_STOPPING, as a bg_task_stop() that read the word while its
 * task lived. */
static void ru_late_stop_hook(void)
{
    __atomic_fetch_or(&bt.word, (uint64_t)(BG_RUNNING ^ BG_STOPPING), __ATOMIC_ACQ_REL);
}

/* That stop comes between a launch's look and its claim: the task is gone all
 * the same, so the launch goes on. */
static void test_bg_late_stop_does_not_refuse(void)
{
    bt_runs = 0;
    TEST_ASSERT_EQUAL_INT(BG_OK, bg_task_launch(&bt, "bg_old", bt_sleeper, NULL, other_cpu(),
                                                NULL));
    TEST_ASSERT_TRUE(test_wait_u32_nonzero("bg_old runs", &bt_runs, TEST_WAIT_S(3)) >= 0);
    ru_old = find_task("bg_old");
    TEST_ASSERT_NOT_NULL(ru_old);
    const bool same = ru_reuse_slot();
    kill_defer_gone_hook_for_test(ru_late_stop_hook);
    const int rc = bg_task_launch(&bt, "bg_new", bt_sleeper, NULL, other_cpu(), NULL);
    kill_defer_gone_hook_for_test(NULL);
    ru_drop(ru_new);
    bg_task_stop(&bt);
    TEST_ASSERT_TRUE_MESSAGE(same, "the test needs the same slot again");
    EXPECT_EQUAL(BG_OK, rc, "a late stop of a task that is gone refused the next one (#1871)");
    expect_bt_idle("bg_new did not end");
}

static void test_bg_no_cpu(void)
{
    TEST_ASSERT_EQUAL_INT(BG_NO_CPU, bg_task_launch(&bt, "bg_test", bt_sleeper, NULL, MAX_CPUS,
                                                    NULL));
    TEST_ASSERT_FALSE_MESSAGE(bg_task_active(&bt), "a failed start left its state taken");
}

/* ---- A launcher or killer out of time ---- */

static bool is_gone(void *ctx)
{
    return find_task(ctx) == NULL;
}

/* Kill `t`, held inside a section that no kill may stop by force: the kill
 * gives up. Then `let_go`, and the task ends by itself. */
static void kill_out_of_time(struct task *t, uint32_t gen, void (*let_go)(void),
                             const char *msg)
{
    static char name[16];
    strncpy(name, t->name, sizeof(name) - 1u);
    const int rc = task_kill_deferring_wait(t, gen, 20u);
    let_go();
    const bool gone = test_wait_until("killed task gone", is_gone, name, TEST_WAIT_S(3)) >= 0;
    EXPECT_EQUAL(TASK_KILL_PENDING, rc, msg);
    TEST_ASSERT_TRUE(gone);
}

static struct task *start_on_cpu1(const char *name, task_entry_t entry, uint32_t *gen)
{
    struct task *t = task_create(name, entry, NULL);
    if (!t) {
        return NULL;
    }
    t->cpu_affinity = 1u;
    *gen = t->generation;
    if (scheduler_add_task_to_cpu(t, 1u) != 0) {
        scheduler_terminate_task(t);
        task_destroy(t);
        return NULL;
    }
    return t;
}

static void bt_let_go(void)
{
    __atomic_store_n(&bt_release, true, __ATOMIC_RELEASE);
}

static void bt_held_prepare(void)
{
    __atomic_store_n(&bt_ended, true, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&bt_release, __ATOMIC_ACQUIRE)) {
        task_sleep_ms(1);
    }
}

static void bt_launcher(void *arg)
{
    (void)arg;
    (void)bg_task_launch(&bt, "bg_test", bt_sleeper, NULL, other_cpu(), bt_held_prepare);
}

/* A launcher killed between taking the state and handing it to the task. */
static void test_bg_kill_launcher(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    __atomic_store_n(&bt_release, false, __ATOMIC_RELEASE);
    __atomic_store_n(&bt_ended, false, __ATOMIC_RELEASE);
    struct task *l = start_on_cpu1("bg_launcher", bt_launcher, &gen);
    TEST_ASSERT_NOT_NULL(l);
    TEST_ASSERT_TRUE(test_wait_flag("launcher held", &bt_ended, TEST_WAIT_S(3)) >= 0);
    kill_out_of_time(l, gen, bt_let_go, "a launcher was stopped with the state taken (#1871)");
    bg_task_stop(&bt);
    expect_bt_idle("a killed launcher left the state taken (#1871)");
}

/* Stopped, but never reclaimed, as when the killer is itself killed halfway:
 * the state must not depend on code that runs after the kill. */
static void test_bg_kill_not_finished(void)
{
    bt_runs = 0;
    TEST_ASSERT_EQUAL_INT(BG_OK, bg_task_launch(&bt, "bg_old", bt_sleeper, NULL, other_cpu(),
                                                NULL));
    TEST_ASSERT_TRUE(test_wait_u32_nonzero("bg_old runs", &bt_runs, TEST_WAIT_S(3)) >= 0);
    struct task *old = find_task("bg_old");
    TEST_ASSERT_NOT_NULL(old);
    scheduler_terminate_task(old);
    const bool idle = test_wait_until("bg_task idle", bt_is_idle, NULL, TEST_WAIT_S(3)) >= 0;
    const int next = bg_task_launch(&bt, "bg_new", bt_sleeper, NULL, other_cpu(), NULL);
    task_destroy(old);
    const bool active = bg_task_active(&bt);
    bg_task_stop(&bt);
    TEST_ASSERT_TRUE_MESSAGE(idle, "a killed task kept its state until its reclaim (#1871)");
    TEST_ASSERT_EQUAL_INT(BG_OK, next);
    TEST_ASSERT_TRUE_MESSAGE(active, "the reclaim of a killed task freed the next one's state");
    expect_bt_idle("bg_new did not end");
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

static struct task *find_preload(uint64_t ticket)
{
    static struct model_preload_info info;
    int slot = 0;
    char name[16];
    if (!preload_slot_of(ticket, &info, &slot)) {
        return NULL;
    }
    uart_snprintf(name, sizeof(name), "preload_%d", slot);
    return find_task(name);
}

static int kill_preload(uint64_t ticket)
{
    struct task *t = find_preload(ticket);
    return t ? task_kill_deferring(t, t->generation) : NOT_THERE;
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

static void preload_let_go(void)
{
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
}

static void preload_starter(void *arg)
{
    (void)arg;
    uint64_t ticket;
    (void)model_preload_start("mnist", &ticket);
}

/* A starter killed between taking the slot and starting its task. */
static void test_preload_kill_starter(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    unload_mnist();
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_CLAIMED);
    struct task *s = start_on_cpu1("preload_st", preload_starter, &gen);
    TEST_ASSERT_NOT_NULL(s);
    wait_held(1u);
    kill_out_of_time(s, gen, preload_let_go,
                     "a preload's starter was stopped with the slot taken (#1869)");
    TEST_ASSERT_TRUE_MESSAGE(model_preload_wait("mnist", 5000u) >= 0,
                             "a killed starter left its slot loading (#1869)");
}

/* As test_bg_kill_not_finished(), for the slot. */
static void test_preload_kill_not_finished(void)
{
    uint64_t ticket = 0, next = 0;
    unload_mnist();
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &ticket));
    wait_held(1u);
    struct task *t = find_preload(ticket);
    TEST_ASSERT_NOT_NULL(t);
    scheduler_terminate_task(t);
    const int waited = model_preload_wait_ticket(ticket, 3000u);
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    const int rc = model_preload_start("mnist", &next);
    task_destroy(t);
    const int idx = model_preload_wait_ticket(next, 5000u);
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_FAILED, waited,
                 "a killed preload kept its slot until its reclaim (#1869)");
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, rc);
    TEST_ASSERT_TRUE_MESSAGE(idx >= 0, "the reclaim of a killed preload ended the next one");
}

/* The model of a finished preload was unloaded and its index has another one:
 * the ticket must not give out that index. */
static void test_preload_ticket_after_unload(void)
{
    uint64_t ticket = 0;
    unload_mnist();
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &ticket));
    const int idx = model_preload_wait_ticket(ticket, 5000u);
    TEST_ASSERT_TRUE(idx >= 0);
    unload_mnist();
    const int other = rust_model_load("classifier", mnist_onnx_start,
                                      (size_t)(mnist_onnx_end - mnist_onnx_start));
    const int waited = model_preload_wait_ticket(ticket, 0u);
    if (other >= 0) {
        (void)rust_model_unload((uint32_t)other);
    }
    /* The same name again is another load too: a file can have changed. */
    const int again = rust_model_load_builtin_mnist();
    const int waited_again = model_preload_wait_ticket(ticket, 0u);
    EXPECT_EQUAL(idx, other, "the test needs the same index again");
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_REUSED, waited, "a waiter got another model's index (#1869)");
    EXPECT_EQUAL(idx, again, "the test needs the same index again");
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_REUSED, waited_again, "a waiter got a later load (#1869)");
}

/* The model is replaced before its preload has said that it is done: what the
 * ticket names is gone, though the index has a model of the same name. */
static void test_preload_ticket_not_of_a_swap(void)
{
    uint64_t ticket = 0;
    unload_mnist();
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_LOADED);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &ticket));
    wait_held(1u);
    const int idx = rust_model_find("mnist");
    const int swapped = idx < 0 ? -1 : rust_model_swap((uint32_t)idx, "mnist", mnist_onnx_start,
                                                       (size_t)(mnist_onnx_end - mnist_onnx_start));
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    const int waited = model_preload_wait_ticket(ticket, 5000u);
    TEST_ASSERT_EQUAL_INT(0, swapped);
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_REUSED, waited, "a waiter got a later load (#1869)");
}

static uint64_t pw_ticket;
static int pw_rc;               /* before pw_done */
static bool pw_done;

static void pw_waiter(void *arg)
{
    (void)arg;
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    pw_rc = model_preload_wait_ticket(pw_ticket, 2000u);
    __atomic_store_n(&pw_done, true, __ATOMIC_RELEASE);
}

static bool is_on_cpu0(void *ctx)
{
    return ((const struct task *)ctx)->assigned_cpu == 0u;
}

/* A waiter of higher priority on the CPU of the load it waits for. */
static void test_preload_wait_lets_the_load_run(void)
{
    unload_mnist();
    __atomic_store_n(&pw_done, false, __ATOMIC_RELEASE);
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &pw_ticket));
    wait_held(1u);
    struct task *load = find_preload(pw_ticket);
    TEST_ASSERT_NOT_NULL(load);
    TEST_ASSERT_EQUAL_INT(0, sched_set_task_affinity(load, 0u));
    TEST_ASSERT_TRUE(test_wait_until("load on CPU 0", is_on_cpu0, load, TEST_WAIT_S(3)) >= 0);

    struct task *t = task_create_with_priority("preload_wait", pw_waiter, NULL,
                                               TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(t);
    t->cpu_affinity = 0u;
    TEST_ASSERT_EQUAL_INT(0, scheduler_add_task_to_cpu(t, 0u));
    TEST_ASSERT_TRUE(test_wait_flag("preload waiter", &pw_done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_TRUE_MESSAGE(pw_rc >= 0, "a waiter kept the load off its CPU (#1869)");
}

/* 49 characters, as many as slm.model_preload() once passed on, and a longer
 * path that begins with them. */
#define LUA_SHORT "/mnt/files/kill-latch-a-path-of-49-characters-abc"
_Static_assert(sizeof(LUA_SHORT) == 50, "49 characters and the NUL");
#define LUA_LONG  LUA_SHORT "-and-more"

static bool write_mnist(const char *path);

static void test_lua_preload_takes_the_whole_path(void)
{
    if (!write_mnist(LUA_SHORT) || !write_mnist(LUA_LONG)) {
        TEST_IGNORE_MESSAGE("no /mnt/files here");
    }
    const int rc = shell_execute("lua-admin -e \"assert(slm.model_preload('" LUA_LONG "') == 0)\"");
    const int idx_long = model_preload_wait(LUA_LONG, 5000u);
    const int idx_short = model_preload_wait(LUA_SHORT, 5000u);
    if (idx_long >= 0) {
        (void)rust_model_unload((uint32_t)idx_long);
    }
    if (idx_short >= 0) {
        (void)rust_model_unload((uint32_t)idx_short);
    }
    (void)shell_execute("rm " LUA_LONG);
    (void)shell_execute("rm " LUA_SHORT);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE_MESSAGE(idx_long >= 0, "slm.model_preload cut the path (#1869)");
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_NONE, idx_short, "slm.model_preload loaded another file");
}

/* A model loaded under a name of its own is found by it. */
static void test_preload_finds_a_named_model(void)
{
    uint64_t ticket = 0;
    const int a = rust_model_load("classifier", mnist_onnx_start,
                                  (size_t)(mnist_onnx_end - mnist_onnx_start));
    const int found = model_preload_wait("classifier", 0u);
    const int rc = model_preload_start("classifier", &ticket);
    if (a >= 0) {
        (void)rust_model_unload((uint32_t)a);
    }
    TEST_ASSERT_TRUE(a >= 0);
    EXPECT_EQUAL(a, found, "a wait did not find a loaded model by its name");
    EXPECT_EQUAL(MODEL_PRELOAD_LOADED, rc, "a loaded model was not found by its name");
}

/* A name longer than the registry keeps is refused, not cut: cut, two models
 * could share it. */
static void test_model_name_too_long(void)
{
    char name[VFS_MAX_PATH + 1];
    memset(name, 'n', sizeof(name));
    name[VFS_MAX_PATH] = '\0';
    const size_t len = (size_t)(mnist_onnx_end - mnist_onnx_start);
    const int refused = rust_model_load(name, mnist_onnx_start, len);
    name[VFS_MAX_PATH - 1] = '\0';
    const int longest = rust_model_load(name, mnist_onnx_start, len);
    const int found = rust_model_find(name);
    /* No path: with the directory before it, it would be too long. */
    uint64_t ticket = 0;
    const int waited = model_preload_wait(name, 0u);
    const int started = model_preload_start(name, &ticket);
    name[VFS_MAX_PATH - 1] = 'n';
    const int cut = rust_model_find(name);
    const int swapped = longest < 0 ? 0
                                    : rust_model_swap((uint32_t)longest, name, mnist_onnx_start,
                                                      len);
    const int too_long = model_preload_start(name, &ticket);
    if (longest >= 0) {
        (void)rust_model_unload((uint32_t)longest);
    }
    TEST_ASSERT_TRUE_MESSAGE(refused < 0, "a load cut the model's name (#1882)");
    TEST_ASSERT_TRUE(longest >= 0);
    TEST_ASSERT_EQUAL_INT(longest, found);
    EXPECT_EQUAL(longest, waited, "a wait did not find a loaded model by its long name");
    EXPECT_EQUAL(MODEL_PRELOAD_LOADED, started, "a loaded model was not found by its long name");
    EXPECT_EQUAL(MODEL_PRELOAD_ERR_PATH, too_long, "a path that is too long was accepted");
    TEST_ASSERT_EQUAL_INT(-1, cut);
    TEST_ASSERT_TRUE_MESSAGE(swapped < 0, "a swap cut the model's name (#1882)");
    TEST_ASSERT_EQUAL_INT(0, shell_execute(
        "lua-admin -e \"assert(slm.model_load('/x', string.rep('n', 127)) == -1)\""));
    TEST_ASSERT_EQUAL_INT(0, shell_execute(
        "lua-admin -e \"assert(not pcall(slm.model_load, '/x', string.rep('n', 128)))\""));
    TEST_ASSERT_EQUAL_INT(0, shell_execute(
        "lua-admin -e \"assert(not pcall(slm.model_swap, 0, '/x', string.rep('n', 128)))\""));
}

/* A result stays with its ticket until every older one is gone, and an old
 * ticket never gets a later load's result. */
static void test_preload_ticket_names_one_load(void)
{
    uint64_t first = 0, last = 0;
    if (shell_execute("write " LONG_A " not-a-model") != 0) {
        TEST_IGNORE_MESSAGE("no /mnt/files here");
    }
    unload_mnist();
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &first));
    const int idx = model_preload_wait_ticket(first, 5000u);
    TEST_ASSERT_TRUE(idx >= 0);
    for (uint32_t i = 0; i < MODEL_PRELOAD_MAX; i++) {
        EXPECT_EQUAL(idx, model_preload_wait_ticket(first, 0u),
                                      "a newer preload took the slot of the latest result");
        TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start(LONG_A, &last));
        TEST_ASSERT_TRUE(last != first);
        TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_WAIT_FAILED, model_preload_wait_ticket(last, 5000u));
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
 * the first 31 characters. */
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

/* A path of 31 characters, equal to the first 31 of a loaded model's: still
 * another model. */
#define SHOWN_A "/mnt/files/kill-latch-a-rather-"
_Static_assert(sizeof(SHOWN_A) == 32, "31 characters and the NUL");

static void test_preload_first_31_are_not_the_other_model(void)
{
    if (shell_execute("write " SHOWN_A " not-a-model") != 0) {
        TEST_IGNORE_MESSAGE("no /mnt/files here");
    }
    const int a = rust_model_load(LONG_A, mnist_onnx_start,
                                  (size_t)(mnist_onnx_end - mnist_onnx_start));
    uint64_t ticket = 0;
    const int shown = rust_model_find(SHOWN_A);
    const int found = model_preload_wait(SHOWN_A, 0u);
    const int rc = model_preload_start(SHOWN_A, &ticket);
    const int end = model_preload_wait_ticket(ticket, 5000u);
    if (a >= 0) {
        (void)rust_model_unload((uint32_t)a);
    }
    (void)shell_execute("rm " SHOWN_A);
    TEST_ASSERT_TRUE(a >= 0);
    EXPECT_EQUAL(-1, shown, "a name found a longer one (#1882)");
    EXPECT_EQUAL(MODEL_PRELOAD_WAIT_NONE, found, "a wait returned another model's index (#1869)");
    EXPECT_EQUAL(MODEL_PRELOAD_STARTED, rc, "another model counted as this one (#1869)");
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_WAIT_FAILED, end);
}

#define BASE_A  "kill-latch-a-rather-long-basename-1"
#define BASE_B  "kill-latch-a-rather-long-basename-2"
_Static_assert(sizeof(BASE_A) > 32, "longer than the registry once kept");

static bool write_mnist(const char *path)
{
    const char *subpath;
    struct lfs_mount *mnt = vfs_get_mount_ctx(path, &subpath);
    if (!mnt) {
        return false;
    }
    const uint32_t len = (uint32_t)(mnist_onnx_end - mnist_onnx_start);
    int fd = littlefs_file_open(mnt, subpath, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (fd < 0) {
        return false;
    }
    const bool ok = littlefs_file_write(mnt, fd, mnist_onnx_start, len) == (int)len;
    return littlefs_file_close(mnt, fd) == 0 && ok;
}

/* The commands take a model's name from its file, whole: two files alike in
 * the first 31 characters are two names (#1882). */
static void test_model_commands_keep_long_names(void)
{
    int swapped = -1, a = -1, b = -1, lua_b = -1, idx[3] = { -1, -1, -1 };
    bool shown_whole = false;
    if (!write_mnist("/mnt/files/" BASE_A ".onnx") || !write_mnist("/mnt/files/" BASE_B ".onnx")) {
        TEST_IGNORE_MESSAGE("no /mnt/files here");
    }
    if (shell_execute("model load /mnt/files/" BASE_A ".onnx") == 0) {
        a = idx[0] = rust_model_find(BASE_A);
        b = rust_model_find(BASE_B);                /* not loaded */
        static RustModelInfo info;
        shown_whole = a >= 0 && rust_model_get_info((uint32_t)a, &info) == 0 &&
                      strcmp((const char *)info.name, BASE_A) == 0;
    }
    if (a >= 0) {
        char cmd[96];
        uart_snprintf(cmd, sizeof(cmd), "model swap %d /mnt/files/" BASE_B ".onnx", a);
        if (shell_execute(cmd) == 0) {
            swapped = rust_model_find(BASE_B);
        }
    }
    if (shell_execute("lua-admin -e \"slm.model_load('/mnt/files/" BASE_A ".onnx')\"") == 0) {
        lua_b = idx[1] = rust_model_find(BASE_A);
    }
    for (uint32_t i = 0; i < 2u; i++) {
        if (idx[i] >= 0) {
            (void)rust_model_unload((uint32_t)idx[i]);
        }
    }
    (void)shell_execute("rm /mnt/files/" BASE_A ".onnx");
    (void)shell_execute("rm /mnt/files/" BASE_B ".onnx");
    TEST_ASSERT_TRUE_MESSAGE(a >= 0, "`model load` cut the model's name (#1882)");
    TEST_ASSERT_TRUE_MESSAGE(shown_whole, "lists show a cut name (#1882)");
    TEST_ASSERT_EQUAL_INT(-1, b);
    EXPECT_EQUAL(a, swapped, "`model swap` cut the model's name (#1882)");
    TEST_ASSERT_TRUE_MESSAGE(lua_b >= 0 && lua_b != a, "slm.model_load cut the name (#1882)");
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
 * it a second time, and must not claim that it started. */
static void test_component_does_not_load_twice(void)
{
    uint64_t ticket = 0;
    unload_mnist();
    const uint32_t before = rust_model_count();
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &ticket));
    const int comp = component_run("digit_classifier");
    const uint32_t meanwhile = rust_model_count();
    const int registered = component_find("digit_classifier");
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    const int idx = model_preload_wait_ticket(ticket, 5000u);
    const uint32_t after = rust_model_count();
    const int again = component_run("digit_classifier");
    task_sleep_ms(50);
    const bool runs = find_task("digit_classifie") != NULL;
    EXPECT_EQUAL(before, meanwhile,
                                     "a wait that timed out started a second load (#1869)");
    EXPECT_EQUAL(-1, comp, "a component without its model counts as started");
    TEST_ASSERT_EQUAL_INT(-1, registered);
    TEST_ASSERT_TRUE(idx >= 0);
    TEST_ASSERT_EQUAL_UINT32(before + 1u, after);
    TEST_ASSERT_TRUE(again >= 0);
    TEST_ASSERT_TRUE_MESSAGE(runs, "the component did not start once its model was there");
}

static void component_starter(void *arg)
{
    (void)arg;
    (void)component_run("digit_classifier");
}

static bool task_sleeps(void *name)
{
    const struct task *t = find_task(name);
    return t && __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED;
}

/* Until `name` was seen asleep: it has come to the wait it is here for. */
static void wait_asleep(const char *name)
{
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("asleep", task_sleeps, (void *)(uintptr_t)name,
                                             TEST_WAIT_S(3)) >= 0,
                             "the task did not come to its wait");
}

static bool task_there(void *name)
{
    return find_task(name) != NULL;
}

/* component_starter() has started its component, or fails in 5 s. */
static bool classifier_starts(void)
{
    return test_wait_until("component started", task_there, "digit_classifie",
                           TEST_WAIT_S(5)) >= 0;
}

/* A component that waits for a preload which is then killed loads the model
 * itself: it must not start without it. */
static void test_component_loads_after_a_killed_preload(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    uint64_t ticket = 0;
    unload_mnist();
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &ticket));
    wait_held(1u);
    TEST_ASSERT_NOT_NULL(start_on_cpu1("comp_starter", component_starter, &gen));
    wait_asleep("comp_starter");
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_preload(ticket));
    TEST_ASSERT_TRUE_MESSAGE(classifier_starts() && rust_model_find("mnist") >= 0,
                             "a component did not load the model of a killed preload (#1869)");
}

/* While a component waits for its model it has no registry entry: another
 * one could be unregistered in its place when the wait times out. */
static void test_component_wait_holds_no_slot(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    uint64_t ticket = 0;
    unload_mnist();
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_START);
    TEST_ASSERT_EQUAL_INT(MODEL_PRELOAD_STARTED, model_preload_start("mnist", &ticket));
    wait_held(1u);
    TEST_ASSERT_NOT_NULL(start_on_cpu1("comp_starter", component_starter, &gen));
    wait_asleep("comp_starter");
    const int entry = component_find("digit_classifier");
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    const bool started = classifier_starts();
    TEST_ASSERT_EQUAL_INT(-1, entry);
    TEST_ASSERT_TRUE(started);
}

/* A model that can't be loaded: the start must fail, not leave a component
 * that ends at once. Every registry slot is taken by a pinned model here. */
static void test_component_without_its_model_does_not_start(void)
{
    enum { FILL_MAX = 8 };      /* MAX_MODELS in registry.rs */
    int filled[FILL_MAX];
    uint32_t n = 0;
    unload_mnist();
    while (n < FILL_MAX) {
        char name[16];
        uart_snprintf(name, sizeof(name), "fill_%u", n);
        const int idx = rust_model_load(name, mnist_onnx_start,
                                        (size_t)(mnist_onnx_end - mnist_onnx_start));
        if (idx < 0) {
            break;
        }
        (void)rust_model_pin((uint32_t)idx);
        filled[n++] = idx;
    }
    const int comp = component_run("digit_classifier");
    const int entry = component_find("digit_classifier");
    const bool loaded = rust_model_find("mnist") >= 0;
    while (n > 0u) {
        n--;
        (void)rust_model_unpin((uint32_t)filled[n]);
        (void)rust_model_unload((uint32_t)filled[n]);
    }
    TEST_ASSERT_FALSE_MESSAGE(loaded, "the registry was not full");
    EXPECT_EQUAL(-1, comp, "a component without its model counts as started");
    TEST_ASSERT_EQUAL_INT(-1, entry);
}

/* The other way round: a preload that is asked for while a component loads
 * its model joins that load. */
static void test_preload_joins_a_component_load(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    uint64_t ticket = 0;
    unload_mnist();
    const uint32_t before = rust_model_count();
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_LOAD);
    TEST_ASSERT_NOT_NULL(start_on_cpu1("comp_starter", component_starter, &gen));
    wait_held(1u);
    const int rc = model_preload_start("mnist", &ticket);
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    const int idx = model_preload_wait("mnist", 5000u);
    task_sleep_ms(50);
    EXPECT_EQUAL(MODEL_PRELOAD_JOINED, rc, "a component's load did not count as one (#1869)");
    TEST_ASSERT_TRUE(idx >= 0);
    TEST_ASSERT_EQUAL_UINT32(before + 1u, rust_model_count());
}

/* `component send`, from a task of higher priority than the echo task's IDLE
 * on the same CPU: the sender must not keep the echo task from running. */
static int send_echo(void)
{
    return shell_execute("component send hello");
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

static bool es_sent;
static int es_rc;               /* before es_sent */

static void es_sender(void *arg)
{
    (void)arg;
    es_rc = shell_execute("component send hello");
    __atomic_store_n(&es_sent, true, __ATOMIC_RELEASE);
}

/* A message on its way when its receiver is killed: the sender is told, and
 * does not wait out its 5 s. This task keeps CPU 0 from the echo task (IDLE)
 * until the kill, so that the message stays unanswered. */
static void test_echo_killed_during_send(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    __atomic_store_n(&es_sent, false, __ATOMIC_RELEASE);
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    TEST_ASSERT_NOT_NULL(start_on_cpu1("echo_sender", es_sender, &gen));
    for (uint32_t ms = 0; ms < 3000u && !component_echo_unread_for_test(); ms++) {
        timer_busy_wait_us(1000u);
    }
    const bool on_its_way = component_echo_unread_for_test();
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_named("echo"));
    TEST_ASSERT_TRUE_MESSAGE(on_its_way, "the message was not sent before the kill");
    TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("send ended", &es_sent, 2000000u) >= 0,
                             "a sender waited for a killed echo task (#1871)");
    TEST_ASSERT_EQUAL_INT(-1, es_rc);
}

/* The same with a stop, which the echo task sees in its loop (#1174). It may
 * still take the message if it is past that check, and then the sender must be
 * told so. */
static void test_echo_stopped_during_send(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    __atomic_store_n(&es_sent, false, __ATOMIC_RELEASE);
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    const uint32_t before = component_echo_count_for_test();
    TEST_ASSERT_NOT_NULL(start_on_cpu1("echo_sender", es_sender, &gen));
    for (uint32_t ms = 0; ms < 3000u && !component_echo_unread_for_test(); ms++) {
        timer_busy_wait_us(1000u);
    }
    const bool on_its_way = component_echo_unread_for_test();
    TEST_ASSERT_EQUAL_INT(0, component_stop("echo"));
    TEST_ASSERT_TRUE_MESSAGE(on_its_way, "the message was not sent before the stop");
    TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("send ended", &es_sent, 2000000u) >= 0,
                             "a sender waited for a stopped echo task");
    EXPECT_EQUAL(component_echo_count_for_test() == before ? -1 : 0, es_rc,
                 "the sender was told the wrong end of its message");

    TEST_ASSERT_EQUAL_INT(-1, send_echo());
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    TEST_ASSERT_EQUAL_INT(0, send_echo());
    TEST_ASSERT_EQUAL_INT(0, component_stop("echo"));
}

static enum component_echo_point eh_at;     /* where the hook holds a task */
static bool eh_in;              /* the first one there is held */
static bool eh_go;              /* it may go on */
static bool ea_sent, eb_sent;
static int ea_rc, eb_rc;        /* before ea_sent, eb_sent */

extern int component_send_echo(const char *message);

static void eh_hook(enum component_echo_point at)
{
    if (at == eh_at && !__atomic_exchange_n(&eh_in, true, __ATOMIC_ACQ_REL)) {
        while (!__atomic_load_n(&eh_go, __ATOMIC_ACQUIRE)) {
            task_sleep_ms(1);
        }
    }
}

static void eh_hold(enum component_echo_point at)
{
    eh_at = at;
    __atomic_store_n(&ea_sent, false, __ATOMIC_RELEASE);
    __atomic_store_n(&eb_sent, false, __ATOMIC_RELEASE);
    __atomic_store_n(&eh_in, false, __ATOMIC_RELEASE);
    __atomic_store_n(&eh_go, false, __ATOMIC_RELEASE);
    component_echo_hook_for_test(eh_hook);
}

/* Not through the shell, which runs one `component send` at a time. */
static void ea_sender(void *arg)
{
    (void)arg;
    ea_rc = component_send_echo("first");
    __atomic_store_n(&ea_sent, true, __ATOMIC_RELEASE);
}

static void eb_sender(void *arg)
{
    (void)arg;
    eb_rc = component_send_echo("second");
    __atomic_store_n(&eb_sent, true, __ATOMIC_RELEASE);
}

/* Asleep, so that the echo task (IDLE) can run: test_wait_flag() yields. */
static bool sleep_until(const bool *flag, uint32_t limit_ms)
{
    for (uint32_t ms = 0; ms < limit_ms && !__atomic_load_n(flag, __ATOMIC_ACQUIRE); ms += 10u) {
        task_sleep_ms(10);
    }
    return __atomic_load_n(flag, __ATOMIC_ACQUIRE);
}

/* A sender held up while the echo task is killed and started again, and
 * another one whose message waits meanwhile: the first one must not overwrite
 * it, and the new echo task gets both. This task keeps CPU 0 from the echo
 * task while the second message waits. */
static void test_echo_restart_during_send(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    eh_hold(COMPONENT_ECHO_LOOKS);
    TEST_ASSERT_NOT_NULL(start_on_cpu1("echo_sender", ea_sender, &gen));
    TEST_ASSERT_TRUE(sleep_until(&eh_in, 3000u));
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill_named("echo"));
    task_sleep_ms(20);
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    const uint32_t before = component_echo_count_for_test();

    TEST_ASSERT_NOT_NULL(start_on_cpu1("echo_send_b", eb_sender, &gen));
    for (uint32_t ms = 0; ms < 3000u && !component_echo_unread_for_test(); ms++) {
        timer_busy_wait_us(1000u);
    }
    const bool waits = component_echo_unread_for_test();
    __atomic_store_n(&eh_go, true, __ATOMIC_RELEASE);
    timer_busy_wait_us(50000u);     /* the first sender comes to the mailbox */
    const bool a = sleep_until(&ea_sent, 6000u);
    const bool b = sleep_until(&eb_sent, 6000u);
    TEST_ASSERT_TRUE_MESSAGE(waits, "the second message was not sent");
    TEST_ASSERT_TRUE(a && b);
    EXPECT_EQUAL(0, eb_rc, "a sender for a killed echo task took another's message away (#1871)");
    TEST_ASSERT_EQUAL_INT(0, ea_rc);
    EXPECT_EQUAL(before + 2u, component_echo_count_for_test(),
                 "one message overwrote another (#1871)");
}

/* A sender that has not looked yet when the echo task has printed its message,
 * was stopped, and another one serves another sender: it must still learn
 * that its message arrived. */
static void test_echo_answer_outlives_a_restart(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    const uint32_t before = component_echo_count_for_test();
    eh_hold(COMPONENT_ECHO_SENT);
    TEST_ASSERT_NOT_NULL(start_on_cpu1("echo_sender", ea_sender, &gen));
    TEST_ASSERT_TRUE(sleep_until(&eh_in, 3000u));
    for (uint32_t ms = 0; ms < 3000u && component_echo_count_for_test() == before; ms += 10u) {
        task_sleep_ms(10);
    }
    TEST_ASSERT_EQUAL_UINT32(before + 1u, component_echo_count_for_test());
    TEST_ASSERT_EQUAL_INT(0, component_stop("echo"));
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    TEST_ASSERT_NOT_NULL(start_on_cpu1("echo_send_b", eb_sender, &gen));
    /* Asleep, the second sender has put its message in, if it could. */
    wait_asleep("echo_send_b");
    for (uint32_t ms = 0; ms < 3000u && component_echo_unread_for_test(); ms += 10u) {
        task_sleep_ms(10);
    }
    TEST_ASSERT_FALSE(component_echo_unread_for_test());
    __atomic_store_n(&eh_go, true, __ATOMIC_RELEASE);
    TEST_ASSERT_TRUE(sleep_until(&ea_sent, 6000u) && sleep_until(&eb_sent, 6000u));
    EXPECT_EQUAL(0, ea_rc, "a later message took a sender's answer away (#1871)");
    TEST_ASSERT_EQUAL_INT(0, eb_rc);
    TEST_ASSERT_EQUAL_UINT32(before + 2u, component_echo_count_for_test());
}

/* A kill of the echo task while it handles a message waits until the message
 * is printed, and the sender is told so then and not before. */
static void test_echo_killed_while_it_prints(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    const uint32_t before = component_echo_count_for_test();
    eh_hold(COMPONENT_ECHO_PRINTS);
    TEST_ASSERT_NOT_NULL(start_on_cpu1("echo_sender", ea_sender, &gen));
    TEST_ASSERT_TRUE(sleep_until(&eh_in, 3000u));
    kill_defer_set_wait_ms_for_test(50u);
    const int killed = kill_named("echo");
    const bool too_soon = __atomic_load_n(&ea_sent, __ATOMIC_ACQUIRE);
    __atomic_store_n(&eh_go, true, __ATOMIC_RELEASE);
    TEST_ASSERT_TRUE(sleep_until(&ea_sent, 6000u));
    EXPECT_EQUAL(TASK_KILL_PENDING, killed, "a kill cut a message off (#1871)");
    TEST_ASSERT_FALSE_MESSAGE(too_soon, "a message counted as delivered before it was printed");
    TEST_ASSERT_EQUAL_INT(0, ea_rc);
    TEST_ASSERT_EQUAL_UINT32(before + 1u, component_echo_count_for_test());
    task_sleep_ms(20);
    TEST_ASSERT_NULL(find_task("echo"));
}

/* A message that is being printed when its sender's 5 s are over: the sender
 * must not say that it was not taken. */
static void test_echo_prints_past_the_timeout(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    uint32_t gen;
    TEST_ASSERT_TRUE(component_run("echo") >= 0);
    eh_hold(COMPONENT_ECHO_PRINTS);
    TEST_ASSERT_NOT_NULL(start_on_cpu1("echo_sender", ea_sender, &gen));
    TEST_ASSERT_TRUE(sleep_until(&eh_in, 3000u));
    const bool too_soon = sleep_until(&ea_sent, 5500u);
    __atomic_store_n(&eh_go, true, __ATOMIC_RELEASE);
    TEST_ASSERT_TRUE(sleep_until(&ea_sent, 3000u));
    TEST_ASSERT_FALSE_MESSAGE(too_soon, "a sender gave up a message that was then printed");
    TEST_ASSERT_EQUAL_INT(0, ea_rc);
}
#endif

/* ---- Suite ---- */

/* A failed test must not leave a task or a hold to the next one. */
static void clean_up_after_test(void)
{
    static const char *const names[] = {
        "bg_test", "bg_old", "bg_new", "gpu_race", "preload_st", "echo", "thermal_log",
        "bg_launcher", "echo_sender", "echo_send_b", "comp_starter", "digit_classifie",
        "preload_wait",
    };
#if !defined(PLATFORM_X86_64)
    component_echo_hook_for_test(NULL);
    __atomic_store_n(&eh_go, true, __ATOMIC_RELEASE);
#endif
    model_preload_hold_for_test(MODEL_PRELOAD_HOLD_NONE);
    kill_defer_set_wait_ms_for_test(0u);
    bt_let_go();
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
    RUN_LATCH_TEST(test_gone_when_the_slot_is_reused);
    RUN_LATCH_TEST(test_bg_late_stop_does_not_refuse);
    RUN_LATCH_TEST(test_bg_no_cpu);
    RUN_LATCH_TEST(test_bg_kill_launcher);
    RUN_LATCH_TEST(test_bg_kill_not_finished);
#if defined(PLATFORM_JETSON_ORIN_NANO)
    RUN_LATCH_TEST(test_gpu_race_after_kill);
#endif
#if defined(PLATFORM_JETSON_ORIN_NANO) || defined(PLATFORM_RASPI5)
    RUN_LATCH_TEST(test_thermal_log_after_kill);
#endif
    RUN_LATCH_TEST(test_preload_kills_free_the_slots);
    RUN_LATCH_TEST(test_preload_kill_starter);
    RUN_LATCH_TEST(test_preload_kill_not_finished);
    RUN_LATCH_TEST(test_preload_ticket_after_unload);
    RUN_LATCH_TEST(test_preload_ticket_not_of_a_swap);
    RUN_LATCH_TEST(test_preload_wait_lets_the_load_run);
    RUN_LATCH_TEST(test_lua_preload_takes_the_whole_path);
    RUN_LATCH_TEST(test_preload_finds_a_named_model);
    RUN_LATCH_TEST(test_model_name_too_long);
    RUN_LATCH_TEST(test_preload_ticket_names_one_load);
    RUN_LATCH_TEST(test_preload_one_load_per_model);
    RUN_LATCH_TEST(test_preload_two_starters);
    RUN_LATCH_TEST(test_preload_long_names);
    RUN_LATCH_TEST(test_preload_long_name_is_not_the_other_model);
    RUN_LATCH_TEST(test_preload_first_31_are_not_the_other_model);
    RUN_LATCH_TEST(test_model_commands_keep_long_names);
    RUN_LATCH_TEST(test_preload_kill_frees_the_buffer);
#if !defined(PLATFORM_X86_64)
    RUN_LATCH_TEST(test_component_does_not_load_twice);
    RUN_LATCH_TEST(test_component_loads_after_a_killed_preload);
    RUN_LATCH_TEST(test_component_wait_holds_no_slot);
    RUN_LATCH_TEST(test_component_without_its_model_does_not_start);
    RUN_LATCH_TEST(test_preload_joins_a_component_load);
    RUN_LATCH_TEST(test_echo_after_kill);
    RUN_LATCH_TEST(test_echo_killed_during_send);
    RUN_LATCH_TEST(test_echo_stopped_during_send);
    RUN_LATCH_TEST(test_echo_restart_during_send);
    RUN_LATCH_TEST(test_echo_answer_outlives_a_restart);
    RUN_LATCH_TEST(test_echo_killed_while_it_prints);
    RUN_LATCH_TEST(test_echo_prints_past_the_timeout);
#endif
    return (int)UnityEnd();
}

#endif /* ENABLE_BOOT_TESTS */
