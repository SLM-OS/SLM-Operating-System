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
 *
 * The second half is #1641: a task that does not stop in time is killed by
 * force and what it held is given back from outside; a kill that is refused,
 * abandoned halfway or that cannot get its target off the CPU leaves the
 * right request behind; and session configure, `slm gpu profile`, model load
 * and unload run in kill-deferred sections too.
 */

#include "unity.h"
#include "test_harness.h"

#if defined(ENABLE_BOOT_TESTS)

#include "test_wait.h"
#include "kill_defer.h"
#include "lua_slm.h"
#include "pi_mutex.h"
#include "sched.h"
#include "shell.h"
#include "shell_internal.h"
#include "shell_io.h"
#include "shell_session.h"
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
extern void rust_slm_test_hold_at(uint32_t point);
extern uint32_t rust_slm_test_held_at(void);

/* Where rust_slm_test_hold_at holds a task (kill_hold in runtime/src/lib.rs). */
#define HOLD_NONE       0u
#define HOLD_PROMPT     1u  /* gate and session taken, before the decode */
#define HOLD_REGISTRY   2u  /* a registry reader, registry lock held */
#define HOLD_LOAD       3u  /* rust_slm_load, before it allocates */
#define HOLD_UNLOAD     4u  /* rust_slm_unload, lock held, about to empty the slot */
#define HOLD_CONFIGURE  5u  /* session taken */
#define HOLD_PROFILE    6u  /* session taken */

/* ---- The prompt under test ---- */

static struct {
    uint32_t session;
    uint32_t max_tokens;
    volatile uint32_t tokens;
    volatile bool block;            /* the callback sleeps instead of returning */
    volatile bool spin;             /* the callback spins instead of returning */
    volatile bool blocked;          /* it is in one of the two */
    volatile bool lock;             /* the callback takes `mutex` */
    volatile bool locked;           /* the task holds `mutex` */
    volatile bool done;
    volatile int32_t rc;
    struct task *task;
    uint32_t generation;
    pi_mutex_t mutex;
} job;

static void job_take_mutex(void)
{
    pi_mutex_lock(&job.mutex);
    job.locked = true;
}

static int32_t job_token_cb(void *user, uint32_t id, const uint8_t *bytes, size_t len)
{
    (void)user;
    (void)id;
    (void)bytes;
    (void)len;
    job.tokens++;
    if (job.lock && !job.locked) {
        job_take_mutex();
    }
    while (job.spin) {
        job.blocked = true;
    }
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
    pi_mutex_init(&job.mutex);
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

/* `t`: a task just created, or NULL. */
static void start_job_task(struct task *t)
{
    job.done = false;
    job.tokens = 0;
    job.rc = -99;
    job.task = t;
    TEST_ASSERT_NOT_NULL(job.task);
    job.generation = job.task->generation;
    task_set_affinity(job.task, cpu_count > 1u ? 1u : 0u);
    scheduler_add_task(job.task);
}

static void start_job_as(task_entry_t entry)
{
    start_job_task(task_create("prompt_kill", entry, NULL));
}

static void start_job(void)
{
    start_job_as(job_entry);
}

static bool job_has_tokens(void *ctx)
{
    (void)ctx;
    return job.tokens >= 3u;
}

static void wait_running_prompt(void)
{
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("prompt decoding", job_has_tokens,
                                             NULL, TEST_WAIT_S(3)) >= 0,
                             "the prompt did not start");
    TEST_ASSERT_FALSE(job.done);
}

/* A prompt running in its own task, some tokens out. */
static void start_running_prompt(void)
{
    start_job();
    wait_running_prompt();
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

/* task_kill_deferring() on the job with a short wait. */
static int kill_job_within(uint32_t wait_ms)
{
    kill_defer_set_wait_ms_for_test(wait_ms);
    const int rc = task_kill_deferring(job.task, job.generation);
    kill_defer_set_wait_ms_for_test(0u);
    return rc;
}

static void unlock_job_mutex(void)
{
    if (job.locked) {
        job.locked = false;
        pi_mutex_unlock(&job.mutex);
    }
}

static bool job_mutex_returned;

/* The prompt's callback took a pi_mutex and gives it back before it returns. */
static int32_t locking_token_cb(void *user, uint32_t id, const uint8_t *bytes, size_t len)
{
    const int32_t rc = job_token_cb(user, id, bytes, len);
    unlock_job_mutex();
    job_mutex_returned = true;
    return rc;
}

static void locking_job_entry(void *arg)
{
    (void)arg;
    job.rc = rust_slm_prompt_ex(job.session, (const uint8_t *)"hi", 2u, SLM_PROMPT_RAW,
                                0u, locking_token_cb, NULL, NULL);
    job.done = true;
}

/* A callback that does not return within the kill's wait, and a task that
 * cannot be killed by force either because it holds a pi_mutex it took
 * there: the kill reports TASK_KILL_PENDING, and the task still ends, with
 * everything released, once the prompt does. */
static void test_kill_pending_ends_with_the_prompt(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    job_mutex_returned = false;
    job.lock = true;
    job.block = true;
    start_job_as(locking_job_entry);
    TEST_ASSERT_TRUE(test_wait_flag("in the callback", &job.blocked, TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_TRUE(job.locked);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_PENDING, kill_job_within(30u));
    expect_alive_for(30u);
    /* A second kill joins the first. */
    TEST_ASSERT_EQUAL_INT(TASK_KILL_PENDING, kill_job_within(30u));
    TEST_ASSERT_TRUE(kill_defer_pending_for_test(job.task, job.generation));
    job.block = false;
    expect_everything_back("pending kill", heap);
    TEST_ASSERT_TRUE(job_mutex_returned);
    job.lock = false;
    teardown_prompt();
}

static uint32_t hold_wanted;

static bool task_is_held(void *ctx)
{
    (void)ctx;
    return rust_slm_test_held_at() == hold_wanted;
}

/* The job started by `entry` stands at `point`. */
static void start_job_held_at(task_entry_t entry, uint32_t point)
{
    hold_wanted = point;
    rust_slm_test_hold_at(point);
    start_job_as(entry);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("job held", task_is_held, NULL,
                                             TEST_WAIT_S(3)) >= 0,
                             "the job did not reach the hold");
}

/* A kill while the job stands at `point` waits for it, and ends the task once
 * the hold lets it go on. */
static void kill_waits_at_the_hold(task_entry_t entry, uint32_t point)
{
    start_job_held_at(entry, point);
    start_killer();
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("kill requested", job_kill_pending, NULL,
                                             TEST_WAIT_S(3)) >= 0,
                             "the kill did not wait for the task");
    expect_alive_for(20u);
    TEST_ASSERT_FALSE(killer.done);
    rust_slm_test_hold_at(HOLD_NONE);
    TEST_ASSERT_TRUE(test_wait_flag("kill done", &killer.done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, killer.rc);
    TEST_ASSERT_TRUE(job_task_is_gone(NULL));
    TEST_ASSERT_FALSE(job.done);    /* it ended inside the call */
}

/* Killed with the gate and the session taken, before the first forward step. */
static void test_kill_at_prompt_start(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    kill_waits_at_the_hold(job_entry, HOLD_PROMPT);
    TEST_ASSERT_EQUAL_UINT32(0u, job.tokens);
    expect_everything_back("kill at prompt start", heap);
    teardown_prompt();
}

/* Killed while it holds the registry lock, as a prompt on real weights does
 * for most of each forward step (scripted steps never take it, #1641 item
 * 4): the kill waits until the lock is free again. */
static void test_kill_while_holding_the_registry_lock(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    kill_waits_at_the_hold(job_entry, HOLD_REGISTRY);
    expect_everything_back("kill under the registry lock", heap);
    teardown_prompt();
}

/* ---- Everything else that holds a session or the registry (#1641) ---- */

static void configure_job_entry(void *arg)
{
    (void)arg;
    job.rc = rust_slm_session_configure(job.session, SLM_GPU_CPU, 1u);
    job.done = true;
}

static void profile_job_entry(void *arg)
{
    (void)arg;
    job.rc = rust_slm_session_gpu_profile(job.session);
    job.done = true;
}

static size_t fixture_size;

static void load_job_entry(void *arg)
{
    (void)arg;
    job.rc = rust_slm_load((const uint8_t *)"second", fixture_buf, fixture_size);
    job.done = true;
}

static uint32_t unload_handle;

static void unload_job_entry(void *arg)
{
    (void)arg;
    job.rc = rust_slm_unload(unload_handle);
    job.done = true;
}

static void test_kill_during_session_configure(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    kill_waits_at_the_hold(configure_job_entry, HOLD_CONFIGURE);
    expect_everything_back("kill during configure", heap);
    teardown_prompt();
}

/* A stop while configure has the session (it may be building a GPU program)
 * has no prompt to end: configure finishes, and the next prompt runs to its
 * end instead of stopping at its first step (#1864). */
static void test_stop_during_configure_does_not_reach_the_next_prompt(void)
{
    setup_prompt();
    start_job_held_at(configure_job_entry, HOLD_CONFIGURE);
    TEST_ASSERT_EQUAL_INT(1, rust_slm_session_busy(job.session));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stop(job.session));
    rust_slm_test_hold_at(HOLD_NONE);
    TEST_ASSERT_TRUE(test_wait_flag("configured", &job.done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_EQUAL_INT(0, job.rc);

    job.tokens = 0;
    TEST_ASSERT_EQUAL_INT(0, run_prompt(3u));
    TEST_ASSERT_EQUAL_UINT32(3u, job.tokens);
    SlmStatsC st;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stats(job.session, &st));
    TEST_ASSERT_EQUAL_UINT32(SLM_STOP_MAX_TOKENS, st.last_stop_reason);
    teardown_prompt();
}

static void test_kill_during_gpu_profile(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    kill_waits_at_the_hold(profile_job_entry, HOLD_PROFILE);
    expect_everything_back("kill during slm gpu profile", heap);
    teardown_prompt();
}

/* A killed load leaves no model behind and frees what it parsed; a killed
 * unload finishes. */
static void test_kill_during_model_load_and_unload(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    TEST_ASSERT_EQUAL_INT(0, rust_slm_test_build_cli_fixture(
        fixture_buf, sizeof(fixture_buf), &fixture_size));
    kill_waits_at_the_hold(load_job_entry, HOLD_LOAD);
    TEST_ASSERT_EQUAL_UINT32(1u, rust_slm_count());
    expect_everything_back("kill during load", heap);

    const int second = rust_slm_load((const uint8_t *)"second", fixture_buf, fixture_size);
    TEST_ASSERT_TRUE(second > 0);
    TEST_ASSERT_EQUAL_UINT32(2u, rust_slm_count());
    unload_handle = (uint32_t)second;
    kill_waits_at_the_hold(unload_job_entry, HOLD_UNLOAD);
    TEST_ASSERT_EQUAL_UINT32(1u, rust_slm_count());
    expect_everything_back("kill during unload", heap);
    teardown_prompt();
}

/* ---- A task that does not stop is killed by force (#1641) ---- */

#define CAP_SIZE 1024u
static struct {
    char buf[CAP_SIZE];
    size_t len;
} cap;

static int cap_read_char(struct shell_io *io)
{
    (void)io;
    return -1;
}

static void cap_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && cap.len + 1u < CAP_SIZE; i++) {
        cap.buf[cap.len++] = buf[i];
    }
    cap.buf[cap.len] = '\0';
}

static void cap_flush(struct shell_io *io)
{
    (void)io;
}

static bool cap_is_open(struct shell_io *io)
{
    (void)io;
    return true;
}

/* Run a shell command with its output in cap.buf. */
static int shell_captured(const char *line)
{
    static struct shell_io io;
    memset(&io, 0, sizeof(io));
    io.read_char = cap_read_char;
    io.try_read_char = cap_read_char;
    io.write = cap_write;
    io.flush = cap_flush;
    io.is_open = cap_is_open;
    cap.len = 0;
    cap.buf[0] = '\0';
    struct shell_session *s = shell_session_alloc();
    if (s == NULL) {
        return -100;
    }
    s->io = &io;
    shell_session_bind(task_current(), s);
    const int rc = shell_execute(line);
    shell_session_unbind(task_current());
    s->io = NULL;
    shell_session_free(s);
    return rc;
}

static uint32_t ms_since(uint64_t t0)
{
    return (uint32_t)((timer_get_count() - t0) * 1000u / timer_get_frequency());
}

/* After a forced kill: the job's session says it needs a reload, at once and
 * by name; another session's prompt runs; closing the lost one frees its slot
 * for a new session, whose prompt runs; the model can be unloaded. */
static void expect_usable_after_force(const char *what)
{
    TEST_ASSERT_TRUE_MESSAGE(job_task_is_gone(NULL), "the task is still there");
    TEST_ASSERT_FALSE(job.done);
    job.block = false;
    job.spin = false;
    const uint32_t lost = job.session;
    TEST_ASSERT_EQUAL_INT(1, rust_slm_session_needs_reload(lost));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_busy(lost));

    const uint64_t t0 = timer_get_count();
    TEST_ASSERT_EQUAL_INT(SLM_ERR_NEEDS_RELOAD, run_prompt(3u));
    TEST_ASSERT_EQUAL_INT(SLM_ERR_NEEDS_RELOAD, rust_slm_session_reset(lost));
    TEST_ASSERT_EQUAL_INT(SLM_ERR_NEEDS_RELOAD,
                          rust_slm_session_configure(lost, SLM_GPU_CPU, 1u));
    const uint32_t refused_ms = ms_since(t0);
    char line[48];
    (void)uart_snprintf(line, sizeof(line), "slm prompt %u hi", (unsigned)lost);
    TEST_ASSERT_EQUAL_INT(-1, shell_captured(line));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "needs a reload"));
    TEST_ASSERT_EQUAL_INT(0, shell_captured("slm status"));
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "needs a reload"));

    const int32_t other = rust_slm_golden_open_greedy(0, 64u);
    TEST_ASSERT_TRUE(other >= 0 && (uint32_t)other != lost);
    job.session = (uint32_t)other;
    job.tokens = 0;
    TEST_ASSERT_EQUAL_INT(0, run_prompt(3u));
    TEST_ASSERT_EQUAL_UINT32(3u, job.tokens);

    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_close(lost));
    const int32_t again = rust_slm_golden_open_greedy(0, 64u);
    TEST_ASSERT_EQUAL_INT((int32_t)lost, again);
    job.session = lost;
    job.tokens = 0;
    TEST_ASSERT_EQUAL_INT(0, run_prompt(3u));
    TEST_ASSERT_EQUAL_UINT32(3u, job.tokens);
    uart_printf("  prompt-kill %s: refused with 'needs a reload' in %u ms; another "
                "session and a reopened one both ran\n", what, (unsigned)refused_ms);
    TEST_ASSERT_TRUE(refused_ms < 1000u);
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_close(lost));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_close((uint32_t)other));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_unload(0));
}

/* The issue's case, from the shell: the callback never returns, so the prompt
 * never looks for the kill. */
static void test_stuck_prompt_is_killed_by_force(void)
{
    setup_prompt();
    job.block = true;
    start_job();
    TEST_ASSERT_TRUE(test_wait_flag("in the callback", &job.blocked, TEST_WAIT_S(3)) >= 0);
    char line[32];
    (void)uart_snprintf(line, sizeof(line), "kill %u 200", (unsigned)job.task->id);
    const uint64_t t0 = timer_get_count();
    TEST_ASSERT_EQUAL_INT(0, shell_captured(line));
    const uint32_t ms = ms_since(t0);
    uart_printf("  prompt-kill stuck: kill returned after %u ms: %s", (unsigned)ms, cap.buf);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "killed by force"));
    TEST_ASSERT_TRUE_MESSAGE(ms >= 200u, "the kill did not wait");
    TEST_ASSERT_TRUE_MESSAGE(ms < 3000u, "the kill took far longer than its wait");
    expect_usable_after_force("stuck in the callback");
    teardown_prompt();
}

/* The same with a callback that spins: running, not blocked, when killed. */
static void test_spinning_prompt_is_killed_by_force(void)
{
    setup_prompt();
    job.spin = true;
    start_job();
    TEST_ASSERT_TRUE(test_wait_flag("in the callback", &job.blocked, TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_FORCED, kill_job_within(50u));
    expect_usable_after_force("spinning in the callback");
    teardown_prompt();
}

/* Killed by force with the registry lock held: without the recovery the next
 * use of any model waits for ever. */
static void test_forced_kill_frees_the_registry_lock(void)
{
    setup_prompt();
    start_job_held_at(job_entry, HOLD_REGISTRY);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_FORCED, kill_job_within(50u));
    rust_slm_test_hold_at(HOLD_NONE);
    TEST_ASSERT_EQUAL_UINT32(1u, rust_slm_count());
    expect_usable_after_force("stuck under the registry lock");
    teardown_prompt();
}

/* Killed by force halfway through changing a slot: that slot is emptied, the
 * other model stays usable. */
static void test_forced_kill_during_unload(void)
{
    setup_prompt();
    TEST_ASSERT_EQUAL_INT(0, rust_slm_test_build_cli_fixture(
        fixture_buf, sizeof(fixture_buf), &fixture_size));
    const int second = rust_slm_load((const uint8_t *)"second", fixture_buf, fixture_size);
    TEST_ASSERT_TRUE(second > 0);
    unload_handle = (uint32_t)second;
    start_job_held_at(unload_job_entry, HOLD_UNLOAD);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_FORCED, kill_job_within(50u));
    rust_slm_test_hold_at(HOLD_NONE);
    TEST_ASSERT_EQUAL_UINT32(1u, rust_slm_count());
    TEST_ASSERT_EQUAL_INT(second, rust_slm_load((const uint8_t *)"second", fixture_buf,
                                                fixture_size));
    TEST_ASSERT_EQUAL_INT(0, run_prompt(3u));
    teardown_prompt();
}

/* A raw task_kill() of a prompt, with nobody to clean up after it: the next
 * prompt finds the dead task's gate and session itself. */
static void test_next_prompt_recovers_after_a_raw_kill(void)
{
    setup_prompt();
    start_running_prompt();
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(job.task, job.generation));
    TEST_ASSERT_EQUAL_INT(SLM_ERR_NEEDS_RELOAD, run_prompt(3u));
    expect_usable_after_force("raw task_kill");
    teardown_prompt();
}

static void bounded_job_entry(void *arg)
{
    (void)arg;
    if (kill_defer_enter()) {
        kill_defer_set_bound_ms(400u);
        job.blocked = true;
        while (job.block) {
            task_sleep_ms(1);
        }
        kill_defer_exit();
    }
    job.done = true;
}

/* A section that says it may go longer without a poll gets that long (a GPU
 * step that times out and recovers by itself must not be cut off). */
static void test_section_bound_extends_the_wait(void)
{
    setup_prompt();
    job.block = true;
    start_job_as(bounded_job_entry);
    TEST_ASSERT_TRUE(test_wait_flag("in the section", &job.blocked, TEST_WAIT_S(3)) >= 0);
    const uint64_t t0 = timer_get_count();
    const int rc = task_kill_deferring_wait(job.task, job.generation, 20u);
    const uint32_t ms = ms_since(t0);
    uart_printf("  prompt-kill bound: a 20 ms kill of a section with a 400 ms bound "
                "took %u ms\n", (unsigned)ms);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_FORCED, rc);
    TEST_ASSERT_TRUE(ms >= 400u);
    TEST_ASSERT_TRUE(ms < 3400u);
    TEST_ASSERT_FALSE(job.done);
    teardown_prompt();
}

/* ---- Kills that are refused, abandoned, or cannot finish (#1641) ---- */

static volatile bool job_go;        /* the job passes its next stop */
static volatile bool job_parked;    /* it waits there */

static void job_park(void)
{
    job_parked = true;
    while (!job_go) {
        task_sleep_ms(1);
    }
    job_go = false;
    job_parked = false;
}

static void pass_job_stop(void)
{
    job_go = true;
}

static void wait_job_parked(void)
{
    TEST_ASSERT_TRUE(test_wait_flag("job parked", &job_parked, TEST_WAIT_S(3)) >= 0);
}

/* Stop, prompt, done. */
static void parked_job_entry(void *arg)
{
    (void)arg;
    job_park();
    job_entry(NULL);
}

static void start_parked_job(task_entry_t entry)
{
    job_go = false;
    job_parked = false;
    start_job_as(entry);
    wait_job_parked();
}

/* Lock, stop, prompt, stop, unlock, prompt. */
static void mutex_job_entry(void *arg)
{
    (void)arg;
    job_take_mutex();
    job_park();
    job.rc = run_prompt(0u);
    job_park();
    unlock_job_mutex();
    job_entry(NULL);
}

/* A pi_mutex held since before the prompt: the kill is refused before
 * anything happens to the prompt, not after it was stopped. */
static void test_mutex_holder_is_refused_and_its_prompt_goes_on(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    start_parked_job(mutex_job_entry);
    /* Outside a section: task_kill() refuses, and the claim is taken back. */
    TEST_ASSERT_EQUAL_INT(TASK_KILL_HOLDS_LOCK,
                          task_kill_deferring(job.task, job.generation));
    TEST_ASSERT_FALSE(kill_defer_pending_for_test(job.task, job.generation));
    pass_job_stop();
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("prompt decoding", job_has_tokens, NULL,
                                             TEST_WAIT_S(3)) >= 0,
                             "the refused kill still stopped the next prompt");
    /* Inside one: refused at once, and never requested. */
    TEST_ASSERT_EQUAL_INT(TASK_KILL_HOLDS_LOCK,
                          task_kill_deferring(job.task, job.generation));
    TEST_ASSERT_FALSE(kill_defer_pending_for_test(job.task, job.generation));
    const uint32_t seen = job.tokens;
    task_sleep_ms(30u);
    TEST_ASSERT_TRUE_MESSAGE(job.tokens > seen && !job_parked,
                             "the refused kill stopped the prompt");
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stop(job.session));
    wait_job_parked();
    TEST_ASSERT_EQUAL_INT(0, job.rc);
    /* Unlocked, it can be killed in its next prompt. */
    job.tokens = 0;
    pass_job_stop();
    TEST_ASSERT_TRUE(test_wait_until("prompt decoding", job_has_tokens, NULL,
                                     TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill_deferring(job.task, job.generation));
    expect_everything_back("kill after two refusals", heap);
    teardown_prompt();
}

/* Prompt whose callback locks and keeps the mutex, stop, unlock, prompt. */
static void keeps_mutex_job_entry(void *arg)
{
    (void)arg;
    job.rc = run_prompt(0u);
    job.lock = false;
    job_park();
    unlock_job_mutex();
    job_entry(NULL);
}

/* A pi_mutex taken inside the prompt and still held at its end: the request
 * could not know. The exit drops it, the kill is refused, and the task goes
 * on and can prompt again. */
static void test_mutex_held_at_the_end_refuses_the_kill(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    job.lock = true;
    job.block = true;
    job_go = false;
    job_parked = false;
    start_job_as(keeps_mutex_job_entry);
    TEST_ASSERT_TRUE(test_wait_flag("in the callback", &job.blocked, TEST_WAIT_S(3)) >= 0);
    start_killer();
    TEST_ASSERT_TRUE(test_wait_until("kill requested", job_kill_pending, NULL,
                                     TEST_WAIT_S(3)) >= 0);
    job.block = false;
    wait_job_parked();
    TEST_ASSERT_EQUAL_INT(0, job.rc);
    TEST_ASSERT_TRUE(test_wait_flag("kill done", &killer.done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_HOLDS_LOCK, killer.rc);
    TEST_ASSERT_FALSE(kill_defer_pending_for_test(job.task, job.generation));
    job.tokens = 0;
    pass_job_stop();
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("prompt decoding", job_has_tokens, NULL,
                                             TEST_WAIT_S(3)) >= 0,
                             "the refused kill still stopped the next prompt");
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill_deferring(job.task, job.generation));
    expect_everything_back("kill after a refusal at the end", heap);
    teardown_prompt();
}

/* A killer killed between its claim and its task_kill(). */
static void abandon_a_claim(void)
{
    kill_defer_hold_claim_for_test(true);
    start_killer();
    const uint32_t killer_gen = killer.task->generation;
    for (uint32_t i = 0; i < 3000u && !kill_defer_claim_held_for_test(); i++) {
        task_sleep_ms(1);
    }
    TEST_ASSERT_TRUE(kill_defer_claim_held_for_test());
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(killer.task, killer_gen));
    kill_defer_hold_claim_for_test(false);
    TEST_ASSERT_FALSE(killer.done);
    TEST_ASSERT_TRUE(kill_defer_pending_for_test(job.task, job.generation));
}

/* The claim a dead killer left binds nobody: the target's prompts run, and
 * the next kill ends it without waiting for the dead one. */
static void test_abandoned_claim_binds_nobody(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    start_parked_job(parked_job_entry);
    abandon_a_claim();
    pass_job_stop();
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("prompt decoding", job_has_tokens, NULL,
                                             TEST_WAIT_S(3)) >= 0,
                             "a dead killer's claim still refuses the prompt");
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill_deferring(job.task, job.generation));
    expect_everything_back("kill after an abandoned claim", heap);

    start_parked_job(parked_job_entry);
    abandon_a_claim();
    const uint64_t t0 = timer_get_count();
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill_deferring(job.task, job.generation));
    const uint32_t ms = ms_since(t0);
    uart_printf("  prompt-kill abandoned claim: the next kill took %u ms\n", (unsigned)ms);
    TEST_ASSERT_TRUE_MESSAGE(ms < KILL_DEFER_WAIT_MS / 2u,
                             "the next kill waited for the dead killer");
    expect_everything_back("second kill of an unstarted prompt", heap);
    teardown_prompt();
}

static volatile bool entered_section;

/* Keeps its CPU with IRQs masked until let go, then tries to open a section
 * before it can be switched out. */
static void masked_job_entry(void *arg)
{
    (void)arg;
    const irq_flags_t flags = irq_save();
    job.blocked = true;
    while (!job_go) {
    }
    entered_section = kill_defer_enter();
    job.done = true;
    irq_restore(flags);
    if (entered_section) {
        kill_defer_exit();
    }
    for (;;) {
        yield();
    }
}

/* task_kill() marks a task TERMINATED but gives up on getting it off its CPU
 * (TASK_KILL_LEAKED): until its next schedule() it still runs, and must not
 * open a section it would be stopped inside. */
static void test_leaked_kill_keeps_the_request(void)
{
    if (cpu_count < 2u) {
        TEST_IGNORE_MESSAGE("needs a second CPU");
    }
    setup_prompt();
    job_go = false;
    entered_section = false;
    start_job_as(masked_job_entry);
    TEST_ASSERT_TRUE(test_wait_flag("IRQs masked", &job.blocked, TEST_WAIT_S(3)) >= 0);
    const int rc = task_kill_deferring(job.task, job.generation);
    const bool pending = kill_defer_pending_for_test(job.task, job.generation);
    job_go = true;
    TEST_ASSERT_TRUE(test_wait_flag("section tried", &job.done, TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_LEAKED, rc);
    TEST_ASSERT_FALSE_MESSAGE(entered_section, "a TERMINATED task opened a section");
    TEST_ASSERT_TRUE(pending);
    for (uint32_t i = 0; i < 3000u && !job_task_is_gone(NULL); i++) {
        (void)task_destroy_gen(job.task, job.generation);
        task_sleep_ms(1);
    }
    TEST_ASSERT_TRUE(job_task_is_gone(NULL));
    teardown_prompt();
}

/* Frees the slot of a task that was never queued. */
static void drop_unrun(struct task *t)
{
    t->state = TASK_TERMINATED;
    (void)task_destroy_gen(t, t->generation);
}

/* A new prompt task in `slot`, not queued yet, or NULL. A task gets the first
 * free slot, and a task of an earlier test that ends now can free one before
 * `slot` (#1800): create tasks until it is the turn of `slot`. */
static struct task *create_job_in(const struct task *slot)
{
    static struct task *others[MAX_TASKS];
    uint32_t n = 0;
    struct task *t = task_create("prompt_kill", job_entry, NULL);
    while (t != NULL && t != slot && n < MAX_TASKS) {
        others[n++] = t;
        t = task_create("prompt_kill", job_entry, NULL);
    }
    while (n > 0) {
        drop_unrun(others[--n]);
    }
    return t;
}

/* The request stays in the slot's word after the task ended. The slot's next
 * task has another generation, so it prompts, and is killed, as any other.
 * `begun`: the kill found the prompt running, and the task ended by itself.
 * Otherwise the request is this task's, which lives on: only the generation
 * tells that it is not meant for the slot's next task. */
static void check_slot_after_kill(bool begun, size_t heap)
{
    struct task *const earlier = task_create("earlier", job_entry, NULL);
    TEST_ASSERT_NOT_NULL(earlier);
    if (begun) {
        start_running_prompt();
    } else {
        start_parked_job(parked_job_entry);
    }
    struct task *const slot = job.task;
    const uint32_t old_gen = job.generation;
    const int rc = task_kill_deferring(slot, old_gen);
    drop_unrun(earlier);        /* a slot before `slot` comes free */
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, rc);
    TEST_ASSERT_TRUE(kill_defer_pending_for_test(slot, old_gen));
    TEST_ASSERT_TRUE(test_wait_until("killed prompt reclaimed", job_task_is_gone, NULL,
                                     TEST_WAIT_S(5)) >= 0);
    struct task *const next = create_job_in(slot);
    TEST_ASSERT_TRUE_MESSAGE(next == slot, "the slot was not reused");
    start_job_task(next);
    wait_running_prompt();
    TEST_ASSERT_TRUE(job.generation != old_gen);
    TEST_ASSERT_FALSE(kill_defer_pending_for_test(job.task, job.generation));
    TEST_ASSERT_TRUE(kill_defer_in_section_for_test(job.task, job.generation));
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill_deferring(job.task, job.generation));
    expect_everything_back("kill in a reused slot", heap);
}

static void test_request_does_not_outlive_its_task(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    check_slot_after_kill(true, heap);
    check_slot_after_kill(false, heap);
    teardown_prompt();
}

/* Killed at varying points from its creation into its decode: some kills land
 * before the prompt opens its section (the task stops at once, holding
 * nothing), some inside it (the prompt stops, then the task ends). Each must
 * leave nothing held. The kill and the start race on another CPU, so how many
 * land where depends on the host; one round of each kind is arranged first,
 * and every kind must have been seen. */
static struct {
    uint32_t before;    /* before the prompt began, or at its start */
    uint32_t refused;   /* the kill came first: the prompt took nothing */
    uint32_t inside;    /* in the decode */
} race;

static void count_race_round(void)
{
    if (job.done) {
        race.refused++;
    } else if (job.tokens != 0u) {
        race.inside++;
    } else {
        race.before++;
    }
}

static void race_arranged_rounds(size_t heap)
{
    /* Before the prompt began. */
    start_parked_job(parked_job_entry);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill_deferring(job.task, job.generation));
    count_race_round();
    expect_released("kill before the start", heap, true);
    TEST_ASSERT_EQUAL_UINT32(1u, race.before);

    /* The kill has claimed the task, which begins its prompt before the
     * kill stops it. */
    start_parked_job(parked_job_entry);
    kill_defer_hold_claim_for_test(true);
    start_killer();
    TEST_ASSERT_TRUE(test_wait_until("kill claimed", job_kill_pending, NULL,
                                     TEST_WAIT_S(3)) >= 0);
    pass_job_stop();
    TEST_ASSERT_TRUE(test_wait_flag("prompt refused", &job.done, TEST_WAIT_S(3)) >= 0);
    kill_defer_hold_claim_for_test(false);
    TEST_ASSERT_TRUE(test_wait_flag("kill done", &killer.done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_EQUAL_INT(-1, job.rc);
    TEST_ASSERT_EQUAL_UINT32(0u, job.tokens);
    count_race_round();
    expect_released("kill claimed at the start", heap, true);
    TEST_ASSERT_EQUAL_UINT32(1u, race.refused);

    /* In the decode. */
    start_running_prompt();
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill_deferring(job.task, job.generation));
    count_race_round();
    expect_released("kill in the decode", heap, true);
    TEST_ASSERT_EQUAL_UINT32(1u, race.inside);
}

static void test_kill_races_the_prompt_start(void)
{
    setup_prompt();
    size_t heap = 0;
    settle_heap(&heap);
    memset(&race, 0, sizeof(race));
    race_arranged_rounds(heap);
    for (uint32_t i = 0; i < 24u; i++) {
        start_job();
        const uint64_t until = timer_get_count() +
                               (uint64_t)i * i * 20u * timer_get_frequency() / 1000000u;
        while (timer_get_count() < until) {
        }
        const int rc = task_kill_deferring(job.task, job.generation);
        TEST_ASSERT_TRUE_MESSAGE(rc == TASK_KILL_OK || rc == TASK_KILL_GONE,
                                 "the kill did not end the task");
        count_race_round();
        expect_released("kill racing the start", heap, true);
    }
    uart_printf("  prompt-kill race: %u kills before the first token, %u refused "
                "the prompt, %u in the decode (one of each arranged)\n",
                (unsigned)race.before, (unsigned)race.refused, (unsigned)race.inside);
    TEST_ASSERT_TRUE_MESSAGE(race.before != 0u, "no kill came before the prompt");
    TEST_ASSERT_TRUE_MESSAGE(race.refused != 0u, "no kill refused the prompt");
    TEST_ASSERT_TRUE_MESSAGE(race.inside != 0u, "no kill came inside the prompt");
    TEST_ASSERT_EQUAL_UINT32(27u, race.before + race.refused + race.inside);
    teardown_prompt();
}

/* A failed assert leaves its test early: nothing held for what runs next. */
static void clean_up_after_test(void)
{
    job.block = false;
    job.spin = false;
    job_go = true;
    rust_slm_test_hold_at(HOLD_NONE);
    kill_defer_hold_claim_for_test(false);
    kill_defer_set_wait_ms_for_test(0u);
    if (job.task != NULL && job.task->generation == job.generation) {
        (void)task_kill(job.task, job.generation);
    }
    release_leftovers();
    teardown_prompt();
}

#define RUN_KILL_TEST(fn) \
    do { \
        RUN_TEST(fn); \
        clean_up_after_test(); \
    } while (0)

int test_suite_prompt_kill(void)
{
    UnityBegin("Killed SLM prompt releases what it held (#1636, #1641)");

    RUN_KILL_TEST(test_prompt_after_shell_kill);
    RUN_KILL_TEST(test_prompt_after_lua_task_kill);
    RUN_KILL_TEST(test_ten_kills_in_a_row);
    RUN_KILL_TEST(test_kill_waits_for_the_callback);
    RUN_KILL_TEST(test_kill_pending_ends_with_the_prompt);
    RUN_KILL_TEST(test_kill_at_prompt_start);
    RUN_KILL_TEST(test_kill_while_holding_the_registry_lock);
    RUN_KILL_TEST(test_kill_during_session_configure);
    RUN_KILL_TEST(test_stop_during_configure_does_not_reach_the_next_prompt);
    RUN_KILL_TEST(test_kill_during_gpu_profile);
    RUN_KILL_TEST(test_kill_during_model_load_and_unload);
    RUN_KILL_TEST(test_stuck_prompt_is_killed_by_force);
    RUN_KILL_TEST(test_spinning_prompt_is_killed_by_force);
    RUN_KILL_TEST(test_forced_kill_frees_the_registry_lock);
    RUN_KILL_TEST(test_forced_kill_during_unload);
    RUN_KILL_TEST(test_next_prompt_recovers_after_a_raw_kill);
    RUN_KILL_TEST(test_section_bound_extends_the_wait);
    RUN_KILL_TEST(test_mutex_holder_is_refused_and_its_prompt_goes_on);
    RUN_KILL_TEST(test_mutex_held_at_the_end_refuses_the_kill);
    RUN_KILL_TEST(test_abandoned_claim_binds_nobody);
    RUN_KILL_TEST(test_leaked_kill_keeps_the_request);
    RUN_KILL_TEST(test_request_does_not_outlive_its_task);
    RUN_KILL_TEST(test_kill_races_the_prompt_start);
    return (int)UnityEnd();
}

#endif /* ENABLE_BOOT_TESTS */
