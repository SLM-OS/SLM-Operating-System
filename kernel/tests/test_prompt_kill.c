/*
 * test_prompt_kill.c - a killed SLM prompt gives back what it held (#1636).
 *
 * A prompt holds the one-prompt gate (ffi_cb in runtime/src/lib.rs), its
 * session (the SessionLease: the session is out of its slot), the model
 * registry lock while a forward step runs, and its Rust heap (scratch
 * buffers; with a real model the KV cache lives in the session). Each test
 * runs a real prompt (the small fixture with scripted logits, which loops
 * until something ends it) in its own task, kills that task, and then
 * expects the next prompt to run, nothing to be held and the Rust heap to
 * be back where it was.
 */

#include "unity.h"
#include "test_harness.h"

#if defined(ENABLE_BOOT_TESTS)

#include "test_wait.h"
#include "kill_defer.h"
#include "lua_slm.h"
#include "sched.h"
#include "shell.h"
#include "shell_internal.h"
#include "slm_ffi.h"
#include "smp.h"
#include "task.h"
#include "timer.h"
#include "uart.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Defined in runtime/src/slm/golden.rs and runtime/src/lib.rs (tests only). */
extern int32_t rust_slm_golden_open_greedy(uint32_t model, uint32_t max_ctx);
extern uint32_t rust_slm_test_abandon_prompt(uint32_t session_id);
extern void rust_slm_test_hold_prompt_start(uint32_t on);
extern uint32_t rust_slm_test_prompt_start_held(void);

/* ---- The prompt under test ---- */

static struct {
    uint32_t session;
    uint32_t max_tokens;
    volatile uint32_t tokens;
    volatile bool block;            /* the callback sleeps instead of returning */
    volatile bool blocked;          /* it is sleeping there */
    volatile bool done;
    volatile int32_t rc;
    struct task *task;
    uint32_t generation;
} job;

static int32_t job_token_cb(void *user, uint32_t id, const uint8_t *bytes, size_t len)
{
    (void)user;
    (void)id;
    (void)bytes;
    (void)len;
    job.tokens++;
    while (job.block) {
        job.blocked = true;
        task_sleep_ms(1);
    }
    job.blocked = false;
    return 1;
}

static int32_t run_prompt(uint32_t max_tokens)
{
    return rust_slm_prompt_ex(job.session, (const uint8_t *)"hi", 2u, SLM_PROMPT_RAW,
                              max_tokens, job_token_cb, NULL, NULL);
}

static void job_entry(void *arg)
{
    (void)arg;
    job.rc = run_prompt(job.max_tokens);
    job.done = true;
}

static uint8_t fixture_buf[16384];

/* What a killed prompt may have left from an earlier, failed test. Only
 * frees what a dead task holds: called with no prompt running. */
static void release_leftovers(void)
{
    for (uint32_t i = 0; i < 4u; i++) {
        (void)rust_slm_test_abandon_prompt(i);
    }
}

/* The fixture loaded, session 0 open, one token scripted for ever. */
static void setup_prompt(void)
{
    static const uint32_t script[] = { 'a' };
    release_leftovers();
    for (uint32_t i = 0; i < 4u; i++) {
        rust_slm_session_close(i);
    }
    rust_slm_test_reset();
    size_t size = 0;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_test_build_cli_fixture(
        fixture_buf, sizeof(fixture_buf), &size));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_load((const uint8_t *)"cli", fixture_buf, size));
    const int32_t s = rust_slm_golden_open_greedy(0, 64u);
    TEST_ASSERT_TRUE(s >= 0);
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_configure((uint32_t)s, SLM_GPU_CPU, 1u));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_test_script(script, 1u, 1));
    memset(&job, 0, sizeof(job));
    job.session = (uint32_t)s;
}

static void teardown_prompt(void)
{
    rust_slm_test_script(NULL, 0, 0);
    for (uint32_t i = 0; i < 4u; i++) {
        rust_slm_session_close(i);
    }
    rust_slm_test_reset();
}

static void start_job(void)
{
    job.done = false;
    job.tokens = 0;
    job.rc = -99;
    job.task = task_create("prompt_kill", job_entry, NULL);
    TEST_ASSERT_NOT_NULL(job.task);
    job.generation = job.task->generation;
    task_set_affinity(job.task, cpu_count > 1u ? 1u : 0u);
    scheduler_add_task(job.task);
}

static bool job_has_tokens(void *ctx)
{
    (void)ctx;
    return job.tokens >= 3u;
}

/* A prompt running in its own task, some tokens out. */
static void start_running_prompt(void)
{
    start_job();
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("prompt decoding", job_has_tokens,
                                             NULL, TEST_WAIT_S(3)) >= 0,
                             "the prompt did not start");
    TEST_ASSERT_FALSE(job.done);
}

static bool job_task_is_gone(void *ctx)
{
    (void)ctx;
    return job.task->generation != job.generation;
}

/* The heap a prompt leaves behind once it ended normally: one prompt run to
 * its end first, so allocations made once per session are in the count. */
static void settle_heap(size_t *heap)
{
    TEST_ASSERT_EQUAL_INT(0, run_prompt(3u));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_reset(job.session));
    *heap = rust_heap_used_bytes();
}

/* After the kill: the task is gone, the session is free, the next prompt runs
 * to its end, and the heap is where it was before the killed prompt. */
static void expect_released(const char *what, size_t heap_before, bool may_refuse)
{
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("killed prompt reclaimed", job_task_is_gone,
                                             NULL, TEST_WAIT_S(5)) >= 0,
                             "the killed task was not reclaimed");
    /* The task ended inside the prompt call. Only a kill that was pending
     * when the prompt began lets the call return (-1, nothing taken). */
    TEST_ASSERT_TRUE(!job.done || (may_refuse && job.rc == -1));
    const int32_t busy = rust_slm_session_busy(job.session);
    job.tokens = 0;
    const int32_t rc = run_prompt(3u);
    const uint32_t tokens = job.tokens;
    (void)rust_slm_session_reset(job.session);
    const size_t heap_after = rust_heap_used_bytes();
    /* Nothing left for the test hook to free: the registry lock is free. */
    const uint32_t lock_held = rust_slm_test_abandon_prompt(job.session);
    uart_printf("  prompt-kill %s: session busy %d, next prompt rc %d (%u tokens), "
                "heap %u -> %u bytes, registry lock %s\n", what, (int)busy, (int)rc,
                (unsigned)tokens, (unsigned)heap_before, (unsigned)heap_after,
                lock_held ? "HELD" : "free");
    TEST_ASSERT_TRUE_MESSAGE(busy == 0, "the killed prompt still holds its session");
    TEST_ASSERT_TRUE_MESSAGE(rc == 0, "the prompt after the kill did not run");
    TEST_ASSERT_EQUAL_UINT32(3u, tokens);
    TEST_ASSERT_TRUE_MESSAGE(heap_after == heap_before,
                             "the killed prompt's heap was not freed");
    TEST_ASSERT_TRUE_MESSAGE(lock_held == 0u,
                             "the killed prompt left the registry lock held");
}

static void expect_everything_back(const char *what, size_t heap_before)
{
    expect_released(what, heap_before, false);
}

static void shell_kill(struct task *t)
{
    char num[12];
    (void)uart_snprintf(num, sizeof(num), "%u", t->id);
    char verb[] = "kill";
    char *argv[2] = { verb, num };
    TEST_ASSERT_EQUAL_INT(0, cmd_kill(2, argv));
}

/* ---- Tests ---- */

/* The issue's steps: `kill <id>` of a task in mid-prompt, then a prompt. */
static void test_prompt_after_shell_kill(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    start_running_prompt();
    shell_kill(job.task);
    expect_everything_back("shell kill", heap);
    teardown_prompt();
}

static void test_prompt_after_lua_task_kill(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    start_running_prompt();
    char script[48];
    (void)uart_snprintf(script, sizeof(script), "assert(slm.task_kill(%u))",
                        job.task->id);
    lua_State *L = lua_slm_newstate_admin();
    TEST_ASSERT_NOT_NULL(L);
    const int rc = lua_slm_dostring(L, script);
    lua_slm_close(L);
    TEST_ASSERT_EQUAL_INT(0, rc);
    expect_everything_back("slm.task_kill", heap);
    teardown_prompt();
}

/* Ten kills in a row, each followed by a prompt that runs. */
static void test_ten_kills_in_a_row(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    for (uint32_t i = 0; i < 10u; i++) {
        start_running_prompt();
        shell_kill(job.task);
        expect_everything_back("kill in a row", heap);
    }
    teardown_prompt();
}

/* ---- The kill as a request (kill_defer.h) ---- */

/* A kill from another task, so this one can watch it wait. */
static struct {
    struct task *task;
    volatile int rc;
    volatile bool done;
} killer;

static void killer_entry(void *arg)
{
    (void)arg;
    killer.rc = task_kill_deferring(job.task, job.generation);
    killer.done = true;
}

static void start_killer(void)
{
    killer.done = false;
    killer.rc = -99;
    killer.task = task_create("prompt_killer", killer_entry, NULL);
    TEST_ASSERT_NOT_NULL(killer.task);
    task_set_affinity(killer.task, cpu_count > 2u ? 2u : 0u);
    scheduler_add_task(killer.task);
}

static bool job_kill_pending(void *ctx)
{
    (void)ctx;
    return kill_defer_pending_for_test(job.task, job.generation);
}

/* Sleeps `ms`, checking the target stays alive meanwhile. */
static void expect_alive_for(uint32_t ms)
{
    task_sleep_ms(ms);
    TEST_ASSERT_TRUE_MESSAGE(job.task->generation == job.generation &&
                             job.task->state != TASK_TERMINATED,
                             "the task was killed inside its prompt");
    TEST_ASSERT_TRUE(kill_defer_in_section_for_test(job.task, job.generation));
}

/* The kill comes while the token callback sleeps: the prompt cannot stop
 * until the callback returns, and the kill waits for it. */
static void test_kill_waits_for_the_callback(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    start_running_prompt();
    job.block = true;
    TEST_ASSERT_TRUE(test_wait_flag("in the callback", &job.blocked, TEST_WAIT_S(3)) >= 0);
    const uint32_t seen = job.tokens;
    start_killer();
    TEST_ASSERT_TRUE(test_wait_until("kill requested", job_kill_pending, NULL,
                                     TEST_WAIT_S(3)) >= 0);
    expect_alive_for(50u);
    TEST_ASSERT_FALSE(killer.done);
    job.block = false;
    TEST_ASSERT_TRUE(test_wait_flag("kill done", &killer.done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, killer.rc);
    /* It stopped before the next forward step: no token after the kill. */
    TEST_ASSERT_EQUAL_UINT32(seen, job.tokens);
    expect_everything_back("kill during the callback", heap);
    teardown_prompt();
}

/* A callback that does not return within the kill's wait: the kill reports
 * TASK_KILL_PENDING, and the task still ends, with everything released, once
 * the prompt does. */
static void test_kill_pending_ends_with_the_prompt(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    start_running_prompt();
    job.block = true;
    /* Killed before the callback blocks, the prompt would stop within the
     * wait and the kill return TASK_KILL_OK. */
    TEST_ASSERT_TRUE(test_wait_flag("in the callback", &job.blocked, TEST_WAIT_S(3)) >= 0);
    kill_defer_set_wait_ms_for_test(30u);
    const int rc = task_kill_deferring(job.task, job.generation);
    kill_defer_set_wait_ms_for_test(0u);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_PENDING, rc);
    expect_alive_for(30u);
    /* A second kill joins the first. */
    kill_defer_set_wait_ms_for_test(30u);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_PENDING, task_kill_deferring(job.task, job.generation));
    kill_defer_set_wait_ms_for_test(0u);
    job.block = false;
    expect_everything_back("pending kill", heap);
    teardown_prompt();
}

static bool prompt_start_held(void *ctx)
{
    (void)ctx;
    return rust_slm_test_prompt_start_held() != 0u;
}

/* Killed with the gate and the session taken, before the first forward step. */
static void test_kill_at_prompt_start(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    rust_slm_test_hold_prompt_start(1u);
    start_job();
    TEST_ASSERT_TRUE(test_wait_until("prompt held at its start", prompt_start_held, NULL,
                                     TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_EQUAL_INT(1, rust_slm_session_busy(job.session));
    start_killer();
    TEST_ASSERT_TRUE(test_wait_until("kill requested", job_kill_pending, NULL,
                                     TEST_WAIT_S(3)) >= 0);
    expect_alive_for(20u);
    rust_slm_test_hold_prompt_start(0u);
    TEST_ASSERT_TRUE(test_wait_flag("kill done", &killer.done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, killer.rc);
    TEST_ASSERT_EQUAL_UINT32(0u, job.tokens);
    expect_everything_back("kill at prompt start", heap);
    teardown_prompt();
}

/* Killed at varying points from its creation into its decode: some kills land
 * before the prompt opens its section (the task stops at once, holding
 * nothing), some inside it (the prompt stops, then the task ends). Each must
 * leave nothing held. The kill and the start race on another CPU. */
static void test_kill_races_the_prompt_start(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    uint32_t before = 0, refused = 0, inside = 0;
    for (uint32_t i = 0; i < 24u; i++) {
        start_job();
        const uint64_t until = timer_get_count() +
                               (uint64_t)i * i * 20u * timer_get_frequency() / 1000000u;
        while (timer_get_count() < until) {
        }
        const int rc = task_kill_deferring(job.task, job.generation);
        TEST_ASSERT_TRUE_MESSAGE(rc == TASK_KILL_OK || rc == TASK_KILL_GONE,
                                 "the kill did not end the task");
        if (job.done) {
            refused++;          /* the kill came first: the prompt took nothing */
        } else if (job.tokens != 0u) {
            inside++;
        } else {
            before++;           /* before the prompt began, or at its start */
        }
        expect_released("kill racing the start", heap, true);
    }
    uart_printf("  prompt-kill race: %u kills before the first token, %u refused "
                "the prompt, %u in the decode\n",
                (unsigned)before, (unsigned)refused, (unsigned)inside);
    teardown_prompt();
}

int test_suite_prompt_kill(void)
{
    UnityBegin("Killed SLM prompt releases what it held (#1636)");

    RUN_TEST(test_prompt_after_shell_kill);
    RUN_TEST(test_prompt_after_lua_task_kill);
    RUN_TEST(test_ten_kills_in_a_row);
    RUN_TEST(test_kill_waits_for_the_callback);
    RUN_TEST(test_kill_pending_ends_with_the_prompt);
    RUN_TEST(test_kill_at_prompt_start);
    RUN_TEST(test_kill_races_the_prompt_start);

    /* A failed assert leaves its test early: nothing held for later suites. */
    job.block = false;
    rust_slm_test_hold_prompt_start(0u);
    kill_defer_set_wait_ms_for_test(0u);
    if (job.task != NULL && job.task->generation == job.generation) {
        (void)task_kill(job.task, job.generation);
    }
    release_leftovers();
    teardown_prompt();
    return (int)UnityEnd();
}

#endif /* ENABLE_BOOT_TESTS */
