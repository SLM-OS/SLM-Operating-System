/*
 * test_cpu_boost.c — the CPU clock comes back after every SLM prompt (#1544).
 *
 * One test per way a prompt can end. Each runs a real prompt (the small
 * fixture with scripted logits, which loops until something ends it) in its
 * own task through the production FFI or the `slm` shell verb, waits until
 * the fake clock is raised, ends the prompt that way and expects the rate
 * the clock had before. Then the failure and race cases.
 *
 * BASE_HZ is not the 1.5 GHz a Pi 5 boots at, so a restore that sets a
 * constant fails too.
 *
 * The test_jet_ tests at the end run the same governor with two clocks that
 * rest at a low rate, as on the Jetson, and the clock modes (#39). The
 * test_busy_ tests add the CPU clock and the rule that raises it and the EMC
 * for a CPU that is busy with something else.
 */

#include "unity.h"
#include "test_harness.h"

#if defined(ENABLE_BOOT_TESTS)

#include "test_wait.h"
#include "config.h"
#include "cpu_boost.h"
#if !defined(PLATFORM_X86_64)
#include "gic.h"
#endif
#include "kill_defer.h"
#include "lua_slm.h"
#include "sched.h"
#include "sched_diag.h"
#include "shell.h"
#include "shell_internal.h"
#include "shell_session.h"
#include "slm_ffi.h"
#include "smp.h"
#include "task.h"
#include "timer.h"
#include "uart.h"
#if defined(ENABLE_NETWORKING)
#include "input_wait.h"
#include "net.h"
#include "shell_io_tcp.h"
#include "arch/sys_arch.h"
#endif
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Defined in runtime/src/slm/golden.rs and runtime/src/lib.rs (tests only). */
extern int32_t rust_slm_golden_open_greedy(uint32_t model, uint32_t max_ctx);
extern uint32_t rust_slm_test_abandon_prompt(uint32_t session_id);

#define BASE_HZ     1512000000u
#define HIGH_HZ     CPU_BOOST_TARGET_HZ

/* How often the governor looks here, to keep the suite short (#1628). */
#define TEST_PERIOD_MS  20u

/* How long "stays" means: it covers two looks, each up to a 10 ms tick late. */
#define STAYS_MS    (2u * (TEST_PERIOD_MS + 10u) + 10u)

/* ---- The fake clock ---- */

static struct {
    volatile uint32_t hz;
    uint32_t max;
    int max_rc;
    volatile int get_rc;
    volatile int set_rc;
    bool set_applies_anyway;        /* set_rc fails, the clock changes */
    uint32_t ceiling;               /* 0: none; else the most it reaches */
    volatile uint32_t stuck_sets;   /* this many sets change nothing */
    volatile uint32_t calls;
    volatile uint32_t sets;
    volatile bool hold_get;         /* get_rate waits while set */
    volatile bool hold_set;         /* set_rate waits while set */
    volatile bool hold_applied;     /* set_rate waits after the change */
    volatile bool in_get;
    volatile bool in_set;
    volatile bool other_cpu;        /* a call was made on a CPU other than 0 */
    volatile uint32_t throttled;    /* the firmware's throttle word */
    volatile int throttled_rc;
    volatile uint32_t throttled_reads;
} clk;

/* The governor has a higher priority than this suite's task and may share its
 * CPU, so it sleeps while it is held. The back-off sleep keeps a wake that
 * comes meanwhile, as the mailbox's busy wait does. */
static void hold_while(const volatile bool *flag)
{
    while (*flag) {
        task_backoff_sleep_ms(1);
    }
}

static int fake_get_rate(uint32_t *hz)
{
    clk.calls++;
    clk.other_cpu |= cpu_id() != 0u;
    clk.in_get = true;
    hold_while(&clk.hold_get);
    clk.in_get = false;
    *hz = clk.hz;
    return clk.get_rc;
}

static int fake_get_max(uint32_t *hz)
{
    clk.calls++;
    *hz = clk.max;
    return clk.max_rc;
}

static int fake_set_rate(uint32_t hz)
{
    clk.calls++;
    clk.other_cpu |= cpu_id() != 0u;
    clk.in_set = true;
    hold_while(&clk.hold_set);
    clk.in_set = false;
    clk.sets++;
    if (clk.stuck_sets != 0) {
        clk.stuck_sets--;
        return clk.set_rc;
    }
    if (clk.set_rc == 0 || clk.set_applies_anyway) {
        clk.hz = clk.ceiling != 0 && hz > clk.ceiling ? clk.ceiling : hz;
    }
    hold_while(&clk.hold_applied);
    return clk.set_rc;
}

/* Not in `calls`: one per look, not per prompt. */
static int fake_get_throttled(uint32_t *word)
{
    clk.throttled_reads++;
    *word = clk.throttled;
    return clk.throttled_rc;
}

static int fake_get_temperature(uint32_t *milli_c)
{
    *milli_c = 85300u;
    return 0;
}

static const struct cpu_boost_ops fake_ops = {
    .get_rate = fake_get_rate,
    .get_max = fake_get_max,
    .set_rate = fake_set_rate,
    .get_throttled = fake_get_throttled,
    .get_temperature = fake_get_temperature,
};

/* As on the Pi 5. The Jetson's two clocks are further down (#39). */
static const struct cpu_boost_domain fake_domain = {
    .name = "CPU", .high_hz = HIGH_HZ, .ops = &fake_ops,
};
static const struct cpu_boost_config fake_config = {
    .domains = &fake_domain, .count = 1u,
    .uses = CPU_BOOST_USE(CPU_BOOST_PROMPT_CPU),
};

/* ---- Waits ---- */

static bool clk_is(void *ctx)
{
    return clk.hz == *(const uint32_t *)ctx;
}

static bool wait_clk(const char *what, uint32_t hz)
{
    return test_wait_until(what, clk_is, &hz, TEST_WAIT_S(3)) >= 0;
}

static struct cpu_boost_status status(void)
{
    struct cpu_boost_status s;
    cpu_boost_get_status(&s);
    return s;
}

static bool boost_is_settled(void *ctx)
{
    (void)ctx;
    const struct cpu_boost_status s = status();
    return !s.raised && s.holders == 0;
}

static bool wait_restored(const char *what)
{
    return test_wait_until(what, boost_is_settled, NULL, TEST_WAIT_S(3)) >= 0 &&
           clk.hz == BASE_HZ;
}

/* For a rate that may be gone again before this task looks. */
static bool boost_was_raised(void *ctx)
{
    (void)ctx;
    return status().raises != 0u;
}

static bool boost_was_restored(void *ctx)
{
    (void)ctx;
    return status().restores != 0u;
}

/* Whether the clock kept its rate for STAYS_MS. */
static bool clk_stays(uint32_t hz)
{
    const uint64_t limit = (uint64_t)STAYS_MS * timer_get_frequency() / 1000u;
    const uint64_t t0 = timer_get_count();
    while (timer_get_count() - t0 < limit) {
        if (clk.hz != hz) {
            return false;
        }
        yield();
    }
    return true;
}

static bool wait_flag(const char *what, volatile bool *flag)
{
    return test_wait_flag(what, flag, TEST_WAIT_S(3)) >= 0;
}

/* ---- The prompt under test ---- */

static struct {
    uint32_t session;
    uint32_t max_tokens;
    volatile uint32_t tokens;
    volatile bool block;            /* the callback sleeps instead of returning */
    volatile bool abort;            /* the callback ends the prompt */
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
        task_sleep_ms(1);
    }
    return job.abort ? 0 : 1;
}

static int32_t run_job_prompt(void)
{
    return rust_slm_prompt_ex(job.session, (const uint8_t *)"hi", 2u, SLM_PROMPT_RAW,
                              job.max_tokens, job_token_cb, NULL, NULL);
}

static void job_entry(void *arg)
{
    (void)arg;
    job.rc = run_job_prompt();
    job.done = true;
}

static uint8_t fixture_buf[16384];

static void setup_clock(void)
{
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    memset(&clk, 0, sizeof(clk));
    clk.hz = BASE_HZ;
    clk.max = HIGH_HZ;
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_start(&fake_config));
}

/* The fixture loaded, session 0 open, one token scripted for ever. */
static void load_prompt(void)
{
    static const uint32_t script[] = { 'a' };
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

static void setup_prompt(void)
{
    setup_clock();
    load_prompt();
    /* Loading a model and opening a session leave the clock alone. */
    TEST_ASSERT_EQUAL_UINT32(0u, clk.calls);
}

static void start_job(void (*entry)(void *))
{
    job.task = task_create("boost_prompt", entry, NULL);
    TEST_ASSERT_NOT_NULL(job.task);
    job.generation = job.task->generation;
    task_set_affinity(job.task, cpu_count > 1u ? 1u : 0u);
    scheduler_add_task(job.task);
}

/* A prompt running and the clock raised for it. */
static void start_raised_prompt(void (*entry)(void *))
{
    start_job(entry);
    TEST_ASSERT_TRUE_MESSAGE(wait_clk("clock raised for the prompt", HIGH_HZ),
                             "the prompt did not raise the clock");
    TEST_ASSERT_FALSE(job.done);
    const struct cpu_boost_status s = status();
    TEST_ASSERT_TRUE(s.raised);
    TEST_ASSERT_EQUAL_UINT32(1u, s.holders);
    TEST_ASSERT_EQUAL_UINT32(BASE_HZ, s.saved_hz);
}

static void teardown_prompt(void)
{
    rust_slm_test_script(NULL, 0, 0);
    for (uint32_t i = 0; i < 4u; i++) {
        rust_slm_session_close(i);
    }
    rust_slm_test_reset();
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

#define ASSERT_RESTORED(what) \
    TEST_ASSERT_TRUE_MESSAGE(wait_restored(what), "the clock was not restored: " what)

/* Restored because the prompt ended its boost, not because the governor
 * found the finished task gone: a shell task lives on after its prompt. */
#define ASSERT_ENDED_BY_PROMPT(what) \
    do { \
        ASSERT_RESTORED(what); \
        TEST_ASSERT_EQUAL_UINT32(0u, status().reaped); \
    } while (0)

static bool job_task_is_gone(void *ctx)
{
    (void)ctx;
    return job.task->generation != job.generation;
}

/* ---- Exit paths where the prompt returns ---- */

static void test_boost_ends_with_the_last_token(void)
{
    setup_prompt();
    job.max_tokens = 5u;
    job.block = true;
    start_raised_prompt(job_entry);
    job.block = false;
    TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    TEST_ASSERT_EQUAL_INT(0, job.rc);
    TEST_ASSERT_EQUAL_UINT32(5u, job.tokens);
    ASSERT_RESTORED("normal end");
    const struct cpu_boost_status s = status();
    TEST_ASSERT_EQUAL_UINT32(1u, s.raises);
    TEST_ASSERT_EQUAL_UINT32(1u, s.restores);
    TEST_ASSERT_EQUAL_UINT32(0u, s.reaped);
    TEST_ASSERT_TRUE(clk_stays(BASE_HZ));
    teardown_prompt();
}

/* A prompt that fails after its boost began: without the script the fixture
 * has no layer weights, so the first forward step fails. Returns whether it
 * ended that way. */
static bool run_failing_prompt(void)
{
    rust_slm_test_script(NULL, 0, 0);
    SlmStatsC st;
    return run_job_prompt() == 0 && rust_slm_stats(job.session, &st) == 0 &&
           st.last_stop_reason == SLM_STOP_NO_LOGITS && job.tokens == 0u;
}

static void test_boost_ends_when_the_prompt_fails(void)
{
    setup_prompt();
    TEST_ASSERT_TRUE(run_failing_prompt());
    TEST_ASSERT_EQUAL_UINT32(1u, status().begun);
    TEST_ASSERT_EQUAL_UINT32(0u, status().holders);
    ASSERT_RESTORED("failed prompt");
    TEST_ASSERT_TRUE(clk_stays(BASE_HZ));
    teardown_prompt();
}

/* A prompt refused because its model was unloaded raises nothing (#1159). */
static void test_boost_not_begun_for_a_stale_model(void)
{
    setup_prompt();
    rust_slm_test_reset();
    TEST_ASSERT_EQUAL_INT(SLM_ERR_STALE_MODEL, run_job_prompt());
    TEST_ASSERT_EQUAL_UINT32(0u, status().begun);
    TEST_ASSERT_TRUE(clk_stays(BASE_HZ));
    teardown_prompt();
}

static void test_boost_ends_when_the_callback_aborts(void)
{
    setup_prompt();
    job.block = true;
    start_raised_prompt(job_entry);
    job.abort = true;
    job.block = false;
    TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    ASSERT_ENDED_BY_PROMPT("callback abort");
    SlmStatsC st;
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stats(job.session, &st));
    TEST_ASSERT_EQUAL_UINT32(SLM_STOP_CALLBACK, st.last_stop_reason);
    teardown_prompt();
}

static void test_boost_ends_on_slm_stop(void)
{
    setup_prompt();
    start_raised_prompt(job_entry);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("slm stop 0"));
    TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    ASSERT_ENDED_BY_PROMPT("slm stop");
    teardown_prompt();
}

/* A shell session for the `slm prompt` verb. */
static struct shell_io fake_io;
static volatile bool io_ctrl_c;
static volatile bool io_closed;
static volatile int shell_rc;

static int io_read(struct shell_io *io)
{
    (void)io;
    return -1;
}

static int io_try_read(struct shell_io *io)
{
    (void)io;
    if (io_ctrl_c) {
        io_ctrl_c = false;
        return 0x03;
    }
    return -1;
}

static void io_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    (void)buf;
    (void)len;
}

static void io_flush(struct shell_io *io)
{
    (void)io;
}

static bool io_is_open(struct shell_io *io)
{
    (void)io;
    return !io_closed;
}

static void shell_job_entry(void *arg)
{
    (void)arg;
    struct shell_session *s = shell_session_alloc();
    if (s != NULL) {
        s->io = &fake_io;
        shell_session_bind(task_current(), s);
        shell_rc = shell_execute("slm prompt 0 --raw --max 0 hi");
        shell_session_unbind(task_current());
        s->io = NULL;
        shell_session_free(s);
    }
    job.done = true;
}

static void setup_shell_io(void)
{
    memset(&fake_io, 0, sizeof(fake_io));
    fake_io.read_char = io_read;
    fake_io.try_read_char = io_try_read;
    fake_io.write = io_write;
    fake_io.flush = io_flush;
    fake_io.is_open = io_is_open;
    io_ctrl_c = false;
    io_closed = false;
    shell_rc = -99;
}

static void setup_shell_prompt(void)
{
    setup_prompt();
    setup_shell_io();
}

static void test_boost_ends_on_ctrl_c(void)
{
    setup_shell_prompt();
    start_raised_prompt(shell_job_entry);
    io_ctrl_c = true;
    TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    TEST_ASSERT_EQUAL_INT(0, shell_rc);
    ASSERT_ENDED_BY_PROMPT("Ctrl-C");
    teardown_prompt();
}

/* What a telnet peer that goes away looks like to the shell: is_open turns
 * false, and the prompt's next poll stops it. */
static void test_boost_ends_when_the_connection_closes(void)
{
    setup_shell_prompt();
    start_raised_prompt(shell_job_entry);
    io_closed = true;
    TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    TEST_ASSERT_EQUAL_INT(0, shell_rc);
    ASSERT_ENDED_BY_PROMPT("connection closed");
    teardown_prompt();
}

/* ---- Leaving the system in mid-prompt ---- */

static volatile uint32_t leave_hz;
static volatile uint32_t leave_calls;
static volatile bool leave_prompt_ran;

static void leave_hook(bool power_off)
{
    (void)power_off;
    leave_hz = clk.hz;
    leave_calls = clk.calls;
    leave_prompt_ran = !job.done;
}

/* `reboot` and `shutdown` neither wait for the prompt nor touch the clock:
 * they get to the firmware's reset, which is what puts it back. `force`,
 * because the plain forms would save and freeze /mnt/files. */
static void test_boost_reboot_does_not_wait_for_the_prompt(void)
{
    static const char *const cmds[] = { "reboot force", "shutdown force" };
    setup_prompt();
    start_raised_prompt(job_entry);
    const uint32_t calls = clk.calls;
    for (uint32_t i = 0; i < 2u; i++) {
        leave_hz = 0;
        shell_leave_hook_for_test = leave_hook;
        const int rc = shell_execute(cmds[i]);
        shell_leave_hook_for_test = NULL;
        TEST_ASSERT_EQUAL_INT(0, rc);
        TEST_ASSERT_EQUAL_UINT32(HIGH_HZ, leave_hz);
        TEST_ASSERT_EQUAL_UINT32(calls, leave_calls);
        TEST_ASSERT_TRUE(leave_prompt_ran);
    }
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stop(job.session));
    TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    ASSERT_ENDED_BY_PROMPT("prompt after the hook");
    teardown_prompt();
}

/* ---- Killed prompts ---- */

static void after_kill(const char *what)
{
    TEST_ASSERT_TRUE(test_wait_until("killed prompt reclaimed", job_task_is_gone,
                                     NULL, TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_FALSE(job.done);
    const uint64_t t0 = timer_get_count();
    const bool restored = wait_restored(what);
    uart_printf("  cpu-boost %s: restored %u ms after the kill\n", what,
                (unsigned)((timer_get_count() - t0) * 1000u / timer_get_frequency()));
    if (rust_slm_test_abandon_prompt(job.session) != 0u) {
        uart_printf("  cpu-boost %s: the task died holding the registry lock (#1636)\n", what);
    }
    TEST_ASSERT_TRUE_MESSAGE(restored, "the clock was not restored after a kill");
    TEST_ASSERT_EQUAL_UINT32(1u, status().reaped);
    TEST_ASSERT_EQUAL_UINT32(1u, status().restores);
}

static void test_boost_ends_when_a_running_prompt_is_killed(void)
{
    setup_prompt();
    start_raised_prompt(job_entry);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(job.task, job.generation));
    after_kill("task_kill, decoding");
    teardown_prompt();
}

static void test_boost_ends_when_a_sleeping_prompt_is_killed(void)
{
    setup_prompt();
    job.block = true;
    start_raised_prompt(job_entry);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(job.task, job.generation));
    after_kill("task_kill, in the callback");
    teardown_prompt();
}

/* The shell's `kill` and Lua's slm.task_kill stop a prompt and end its task
 * only after the prompt returned (#1636): the prompt ends its own boost, as
 * for `slm stop`, and the governor reaps nothing. The raw kills above and
 * below still stop the task at once; the governor covers those. */
static void after_deferred_kill(const char *what)
{
    TEST_ASSERT_TRUE(test_wait_until("killed prompt reclaimed", job_task_is_gone,
                                     NULL, TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_FALSE(job.done);
    TEST_ASSERT_TRUE_MESSAGE(wait_restored(what), "the clock was not restored after a kill");
    TEST_ASSERT_EQUAL_UINT32(0u, status().reaped);
    TEST_ASSERT_EQUAL_UINT32(1u, status().restores);
    /* The prompt gave back its session and the registry lock. */
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_busy(job.session));
    TEST_ASSERT_EQUAL_UINT32(0u, rust_slm_test_abandon_prompt(job.session));
}

static void test_boost_ends_on_shell_kill(void)
{
    setup_prompt();
    start_raised_prompt(job_entry);
    char num[12];
    (void)uart_snprintf(num, sizeof(num), "%u", job.task->id);
    char verb[] = "kill";
    char *argv[2] = { verb, num };
    TEST_ASSERT_EQUAL_INT(0, cmd_kill(2, argv));
    after_deferred_kill("shell kill");
    teardown_prompt();
}

static void test_boost_ends_on_lua_task_kill(void)
{
    setup_prompt();
    start_raised_prompt(job_entry);
    char script[48];
    (void)uart_snprintf(script, sizeof(script), "assert(slm.task_kill(%u))",
                        job.task->id);
    lua_State *L = lua_slm_newstate_admin();
    TEST_ASSERT_NOT_NULL(L);
    const int rc = lua_slm_dostring(L, script);
    lua_slm_close(L);
    TEST_ASSERT_EQUAL_INT(0, rc);
    after_deferred_kill("slm.task_kill");
    teardown_prompt();
}

static void test_boost_ends_on_scheduler_terminate_task(void)
{
    setup_prompt();
    start_raised_prompt(job_entry);
    scheduler_terminate_task(job.task);
    (void)task_destroy_gen(job.task, job.generation);
    after_kill("scheduler_terminate_task");
    teardown_prompt();
}

/* Killed while the governor is inside a clock call for it: reading the rate
 * (registered, not raised yet), then in the raise itself. */
static void kill_during(const char *what, volatile bool *hold, volatile bool *inside)
{
    setup_prompt();
    *hold = true;
    start_job(job_entry);
    TEST_ASSERT_TRUE(wait_flag("governor in the clock call", inside));
    TEST_ASSERT_EQUAL_UINT32(BASE_HZ, clk.hz);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(job.task, job.generation));
    *hold = false;
    TEST_ASSERT_TRUE(test_wait_until("the raise goes through", boost_was_raised,
                                     NULL, TEST_WAIT_S(3)) >= 0);
    after_kill(what);
    teardown_prompt();
}

static void test_boost_prompt_killed_before_the_raise(void)
{
    kill_during("killed before the raise", &clk.hold_get, &clk.in_get);
}

static void test_boost_prompt_killed_during_the_raise(void)
{
    kill_during("killed during the raise", &clk.hold_set, &clk.in_set);
}

/* ---- More than one holder ---- */

static void test_boost_lasts_until_the_last_holder_ends(void)
{
    setup_prompt();
    start_raised_prompt(job_entry);
    const uint32_t other = cpu_boost_begin();
    TEST_ASSERT_TRUE(other != 0u);
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stop(job.session));
    TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    TEST_ASSERT_EQUAL_UINT32(1u, status().holders);
    TEST_ASSERT_TRUE_MESSAGE(clk_stays(HIGH_HZ),
                             "restored while another holder was registered");
    cpu_boost_end(other);
    ASSERT_RESTORED("last holder");
    TEST_ASSERT_EQUAL_UINT32(1u, status().raises);
    teardown_prompt();
}

static void test_boost_killed_holder_leaves_the_other_its_clock(void)
{
    setup_prompt();
    start_raised_prompt(job_entry);
    const uint32_t other = cpu_boost_begin();
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(job.task, job.generation));
    TEST_ASSERT_TRUE(clk_stays(HIGH_HZ));
    TEST_ASSERT_EQUAL_UINT32(1u, status().reaped);
    cpu_boost_end(other);
    after_kill("other holder ended");
    teardown_prompt();
}

/* Only one prompt runs at a time today: the second is refused, and must not
 * end the first one's boost. */
static void test_boost_refused_second_prompt_changes_nothing(void)
{
    setup_prompt();
    start_raised_prompt(job_entry);
    TEST_ASSERT_EQUAL_INT(SLM_ERR_BUSY, run_job_prompt());
    TEST_ASSERT_EQUAL_UINT32(1u, status().holders);
    TEST_ASSERT_TRUE(clk_stays(HIGH_HZ));
    TEST_ASSERT_EQUAL_INT(0, rust_slm_stop(job.session));
    TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    ASSERT_RESTORED("first prompt");
    teardown_prompt();
}

/* A new holder arrives while the restore for the last one is in flight. The
 * rate saved for it must be the original one. */
static void test_boost_begin_during_the_restore(void)
{
    setup_clock();
    uint32_t token = cpu_boost_begin();
    TEST_ASSERT_TRUE(wait_clk("raised", HIGH_HZ));
    clk.hold_set = true;
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(wait_flag("governor in the restore", &clk.in_set));
    token = cpu_boost_begin();
    clk.hold_set = false;
    TEST_ASSERT_TRUE(test_wait_until("restored", boost_was_restored, NULL,
                                     TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_TRUE(wait_clk("raised again", HIGH_HZ));
    cpu_boost_end(token);
    ASSERT_RESTORED("second holder");
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static void sleeper_entry(void *arg)
{
    (void)arg;
    for (;;) {
        task_sleep_ms(10);
    }
}

/* The killed holder's slot already holds another live task when the governor
 * looks: the generation tells them apart. */
static void test_boost_reused_task_slot_is_not_the_holder(void)
{
    setup_clock();
    struct task *a = task_create("boost_a", sleeper_entry, NULL);
    TEST_ASSERT_NOT_NULL(a);
    const uint32_t a_gen = a->generation;
    scheduler_add_task(a);
    clk.hold_set = true;
    TEST_ASSERT_TRUE(cpu_boost_begin_as_for_test(a) != 0u);
    TEST_ASSERT_TRUE(wait_flag("governor in the raise", &clk.in_set));
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(a, a_gen));

    /* The governor is held in the fake, so it cannot look in between. */
    struct task *others[8] = { 0 };
    uint32_t n = 0;
    struct task *b = NULL;
    while (n < 8u) {
        others[n] = task_create("boost_b", sleeper_entry, NULL);
        if (others[n] == NULL) {
            break;
        }
        scheduler_add_task(others[n]);
        n++;
        if (others[n - 1u] == a) {
            b = a;
            break;
        }
    }
    /* The raise and the restore can both be over before this task looks
     * again, so wait for the end only. */
    clk.hold_set = false;
    const bool restored = wait_restored("holder with a reused slot");
    for (uint32_t i = 0; i < n; i++) {
        (void)task_kill(others[i], others[i]->generation);
    }
    TEST_ASSERT_NOT_NULL(b);        /* the slot was reused, or no test */
    TEST_ASSERT_TRUE(restored);
    TEST_ASSERT_EQUAL_UINT32(1u, status().raises);
    TEST_ASSERT_EQUAL_UINT32(1u, status().reaped);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A prompt that faults on a Pi 5 secondary takes its CPU down with it: the
 * task stays RUNNING and on_cpu, but is current on no CPU once the CPU has
 * been brought back. */
static void test_boost_task_lost_with_its_cpu(void)
{
    static struct task lost;
    /* The full period, so that the quick looks below fit well inside it. */
    cpu_boost_set_period_for_test(CPU_BOOST_PERIOD_MS);
    setup_clock();
    memset(&lost, 0, sizeof(lost));
    lost.generation = 7u;
    lost.state = TASK_RUNNING;
    lost.on_cpu = 1u;
    TEST_ASSERT_TRUE(cpu_boost_begin_as_for_test(&lost) != 0u);
    TEST_ASSERT_TRUE(wait_clk("raised", HIGH_HZ));
    /* Looks that follow each other at once prove nothing: the task could be
     * in the middle of a context switch. */
    for (uint32_t i = 0; i < 5u; i++) {
        cpu_boost_end(cpu_boost_begin());
        task_sleep_ms(10);
    }
    const uint32_t holders = status().holders;
    const uint32_t hz = clk.hz;
    cpu_boost_set_period_for_test(TEST_PERIOD_MS);
    TEST_ASSERT_EQUAL_UINT32(1u, holders);
    TEST_ASSERT_EQUAL_UINT32(HIGH_HZ, hz);
    cpu_boost_end(cpu_boost_begin());   /* out of the long sleep */
    ASSERT_RESTORED("task lost with its CPU");
    TEST_ASSERT_EQUAL_UINT32(1u, status().reaped);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A dead task whose slot nobody has reclaimed yet: gone, but only once it
 * has left its CPU, because until then it still runs. */
static void test_boost_terminated_task_not_reclaimed(void)
{
    static struct task dead;
    setup_clock();
    memset(&dead, 0, sizeof(dead));
    dead.generation = 7u;
    dead.state = TASK_TERMINATED;
    dead.on_cpu = 1u;
    TEST_ASSERT_TRUE(cpu_boost_begin_as_for_test(&dead) != 0u);
    TEST_ASSERT_TRUE(wait_clk("raised", HIGH_HZ));
    TEST_ASSERT_TRUE(clk_stays(HIGH_HZ));
    __atomic_store_n(&dead.on_cpu, 0u, __ATOMIC_RELEASE);
    ASSERT_RESTORED("terminated task not reclaimed");
    TEST_ASSERT_EQUAL_UINT32(1u, status().reaped);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A prompt's start and end wake the governor; neither waits for its next
 * look, which is a minute away here. */
static void test_boost_does_not_wait_for_the_next_look(void)
{
    cpu_boost_set_period_for_test(60000u);
    setup_clock();
    /* Let the governor make its first look and go to sleep. */
    task_sleep_ms(30);
    const uint32_t token = cpu_boost_begin();
    const bool raised = wait_clk("raised by the wake", HIGH_HZ);
    cpu_boost_end(token);
    const bool restored = wait_restored("restored by the wake");
    cpu_boost_set_period_for_test(TEST_PERIOD_MS);
    TEST_ASSERT_TRUE(raised);
    TEST_ASSERT_TRUE(restored);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A token that was reaped or ended must not end somebody else's boost. */
static void test_boost_stale_token_is_ignored(void)
{
    setup_clock();
    const uint32_t first = cpu_boost_begin();
    cpu_boost_end(first);
    const uint32_t second = cpu_boost_begin();
    TEST_ASSERT_TRUE(second != 0u && second != first);
    cpu_boost_end(first);
    cpu_boost_end(0);
    TEST_ASSERT_EQUAL_UINT32(1u, status().holders);
    cpu_boost_end(second);
    ASSERT_RESTORED("second holder");
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static void test_boost_full_table_refuses(void)
{
    setup_clock();
    uint32_t tokens[16];
    uint32_t n = 0;
    while (n < 16u && (tokens[n] = cpu_boost_begin()) != 0u) {
        n++;
    }
    TEST_ASSERT_TRUE(n >= 4u && n < 16u);
    for (uint32_t i = 0; i < n; i++) {
        cpu_boost_end(tokens[i]);
    }
    ASSERT_RESTORED("full table");
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* ---- Failures ---- */

/* Two prompts whose raise fails still run, with one log line for both. */
static void test_boost_failed_raise_does_not_stop_the_prompt(void)
{
    setup_prompt();
    job.max_tokens = 3u;
    clk.set_rc = -1;
    for (uint32_t i = 1; i <= 2u; i++) {
        job.tokens = 0;
        job.done = false;
        job.block = true;
        start_job(job_entry);
        TEST_ASSERT_TRUE(test_wait_int_at_least("raise tried", (volatile int *)&clk.sets,
                                                (int)(2u * i - 1u), TEST_WAIT_S(3)) >= 0);
        job.block = false;
        TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
        TEST_ASSERT_EQUAL_INT(0, job.rc);
        TEST_ASSERT_EQUAL_UINT32(3u, job.tokens);
        ASSERT_RESTORED("failed raise");
        TEST_ASSERT_EQUAL_UINT32(i, status().raise_failures);
    }
    TEST_ASSERT_EQUAL_UINT32(0u, status().raises);
    TEST_ASSERT_EQUAL_UINT32(1u, status().warnings);
    teardown_prompt();
}

/* The firmware changed the clock but its reply was lost. */
static void test_boost_raise_that_reports_failure_is_restored(void)
{
    setup_clock();
    clk.set_rc = -1;
    clk.set_applies_anyway = true;
    const uint32_t token = cpu_boost_begin();
    TEST_ASSERT_TRUE(wait_clk("raised behind a failure", HIGH_HZ));
    cpu_boost_end(token);
    ASSERT_RESTORED("raise with a lost reply");
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static void test_boost_unreadable_clock_is_left_alone(void)
{
    setup_clock();
    clk.get_rc = -1;
    const uint32_t token = cpu_boost_begin();
    TEST_ASSERT_TRUE(clk_stays(BASE_HZ));
    TEST_ASSERT_EQUAL_UINT32(1u, status().raise_failures);
    TEST_ASSERT_EQUAL_UINT32(0u, clk.sets);
    TEST_ASSERT_FALSE(status().raised);
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static void test_boost_clock_below_the_request_is_accepted(void)
{
    setup_clock();
    clk.ceiling = 2000000000u;
    for (uint32_t i = 0; i < 2u; i++) {
        const uint32_t token = cpu_boost_begin();
        TEST_ASSERT_TRUE(wait_clk("raised as far as it goes", clk.ceiling));
        cpu_boost_end(token);
        ASSERT_RESTORED("lower clock than asked for");
    }
    TEST_ASSERT_EQUAL_UINT32(2u, status().raises);
    TEST_ASSERT_EQUAL_UINT32(1u, status().warnings);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static bool two_restore_failures(void *ctx)
{
    (void)ctx;
    return status().restore_failures >= 2u;
}

/* A restore that changes nothing is retried, not reported as done, and a
 * prompt in between does not make the raised rate the one to restore. */
static void check_failed_restore(uint32_t ceiling, uint32_t high, uint32_t raise_warnings)
{
    setup_clock();
    clk.ceiling = ceiling;
    uint32_t token = cpu_boost_begin();
    TEST_ASSERT_TRUE(wait_clk("raised", high));
    clk.stuck_sets = 1000u;
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(test_wait_until("two failed restores", two_restore_failures,
                                     NULL, TEST_WAIT_S(3)) >= 0);
    struct cpu_boost_status s = status();
    TEST_ASSERT_TRUE(s.raised);
    TEST_ASSERT_EQUAL_UINT32(0u, s.restores);
    TEST_ASSERT_EQUAL_UINT32(BASE_HZ, s.saved_hz);
    TEST_ASSERT_EQUAL_UINT32(raise_warnings + 1u, s.warnings);

    token = cpu_boost_begin();
    TEST_ASSERT_TRUE(clk_stays(high));
    TEST_ASSERT_EQUAL_UINT32(BASE_HZ, status().saved_hz);
    clk.stuck_sets = 0;
    cpu_boost_end(token);
    ASSERT_RESTORED("restore after failures");
    TEST_ASSERT_EQUAL_UINT32(1u, status().restores);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static void test_boost_failed_restore_is_retried(void)
{
    check_failed_restore(0u, HIGH_HZ, 0u);
    /* Raised, but below the target: the next prompt must not take this rate
     * for the one to restore. */
    check_failed_restore(2000000000u, 2000000000u, 1u);
}

static bool nine_restore_failures(void *ctx)
{
    (void)ctx;
    return status().restore_failures >= 9u;
}

static bool no_retry_wait(void *ctx)
{
    (void)ctx;
    return status().retry_ms == 0u;
}

/* The wait between tries doubles up to 60 periods, is kept, and starts over
 * with a new prompt, whose end is tried at once. */
static void test_boost_failed_restore_backs_off(void)
{
    setup_clock();
    uint32_t token = cpu_boost_begin();
    TEST_ASSERT_TRUE(wait_clk("raised", HIGH_HZ));
    cpu_boost_set_period_for_test(1u);
    clk.stuck_sets = 1000u;
    const uint64_t t0 = timer_get_count();
    cpu_boost_end(token);
    const bool nine = test_wait_until("nine failed restores", nine_restore_failures,
                                      NULL, TEST_WAIT_S(5)) >= 0;
    const uint64_t took = (timer_get_count() - t0) * 1000u / timer_get_frequency();
    const uint32_t retry_ms = status().retry_ms;
    token = cpu_boost_begin();
    const bool reset = test_wait_until("wait reset by a prompt", no_retry_wait, NULL,
                                       TEST_WAIT_S(3)) >= 0;
    clk.stuck_sets = 0;
    cpu_boost_end(token);
    const bool restored = wait_restored("after the back-off");
    cpu_boost_set_period_for_test(TEST_PERIOD_MS);
    TEST_ASSERT_TRUE(nine);
    TEST_ASSERT_EQUAL_UINT32(60u, retry_ms);
    TEST_ASSERT_TRUE(took >= 1u + 2u + 4u + 8u + 16u + 32u + 60u + 60u);
    TEST_ASSERT_TRUE(reset);
    TEST_ASSERT_TRUE(restored);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* ---- Throttling ---- */

static bool throttling_was_reported(void *ctx)
{
    return status().throttle_warnings == *(const uint32_t *)ctx;
}

/* Reported once per raise, also when the raise itself already had something
 * to report, and the clock asked for stays. */
static void test_boost_throttling_is_reported_once_per_raise(void)
{
    setup_clock();
    clk.ceiling = 2000000000u;
    clk.throttled = 0x50005u;       /* under-voltage and throttled, now and before */
    for (uint32_t i = 1; i <= 2u; i++) {
        const uint32_t token = cpu_boost_begin();
        TEST_ASSERT_TRUE(test_wait_until("throttling reported", throttling_was_reported,
                                         &i, TEST_WAIT_S(3)) >= 0);
        TEST_ASSERT_TRUE(clk_stays(clk.ceiling));
        TEST_ASSERT_EQUAL_UINT32(i, status().throttle_warnings);
        cpu_boost_end(token);
        ASSERT_RESTORED("throttled prompt");
        TEST_ASSERT_EQUAL_UINT32(i, status().throttle_warnings);
        TEST_ASSERT_EQUAL_UINT32(1u, status().warnings);    /* the ceiling */
    }
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* Bits that only say "since boot" are no news, and every look reads again:
 * throttling that starts later is found. */
static void test_boost_past_throttling_is_not_reported(void)
{
    setup_clock();
    clk.throttled = 0xF0000u;
    const uint32_t token = cpu_boost_begin();
    TEST_ASSERT_TRUE(wait_clk("raised", HIGH_HZ));
    TEST_ASSERT_TRUE(clk_stays(HIGH_HZ));
    TEST_ASSERT_TRUE(clk.throttled_reads != 0u);
    TEST_ASSERT_EQUAL_UINT32(0u, status().throttle_warnings);
    clk.throttled = 0xF0008u;
    uint32_t one = 1u;
    TEST_ASSERT_TRUE(test_wait_until("throttling reported", throttling_was_reported,
                                     &one, TEST_WAIT_S(3)) >= 0);
    cpu_boost_end(token);
    ASSERT_RESTORED("throttled later");
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A prompt that ends before the first look is looked at once, at its end. */
static void test_boost_throttling_in_a_short_prompt(void)
{
    cpu_boost_set_period_for_test(60000u);
    setup_clock();
    const uint32_t token = cpu_boost_begin();
    const bool raised = wait_clk("raised", HIGH_HZ);
    task_sleep_ms(30);              /* the governor sleeps for its minute */
    clk.throttled = 0x4u;
    cpu_boost_end(token);
    const bool restored = wait_restored("short prompt");
    cpu_boost_set_period_for_test(TEST_PERIOD_MS);
    TEST_ASSERT_TRUE(raised);
    TEST_ASSERT_TRUE(restored);
    TEST_ASSERT_EQUAL_UINT32(1u, status().throttle_warnings);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A failed read can take a second: one per raise, not one per look. */
static void test_boost_unreadable_throttling_is_read_once(void)
{
    setup_clock();
    clk.throttled = 0xFu;
    clk.throttled_rc = -1;
    const uint32_t token = cpu_boost_begin();
    TEST_ASSERT_TRUE(wait_clk("raised", HIGH_HZ));
    TEST_ASSERT_TRUE(clk_stays(HIGH_HZ));
    cpu_boost_end(token);
    ASSERT_RESTORED("unreadable throttle word");
    TEST_ASSERT_EQUAL_UINT32(1u, clk.throttled_reads);
    TEST_ASSERT_EQUAL_UINT32(0u, status().throttle_warnings);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* ---- The target rate ---- */

static void check_target(int max_rc, uint32_t max, uint32_t want, uint32_t warnings)
{
    setup_clock();
    clk.max_rc = max_rc;
    clk.max = max;
    for (uint32_t i = 0; i < 2u; i++) {
        const uint32_t token = cpu_boost_begin();
        TEST_ASSERT_TRUE(wait_clk("raised to the target", want));
        cpu_boost_end(token);
        ASSERT_RESTORED("target rate");
    }
    TEST_ASSERT_EQUAL_UINT32(warnings, status().warnings);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* Two prompts each: a maximum below the target is reported once. */
static void test_boost_target_follows_the_firmware_maximum(void)
{
    check_target(0, 1800000000u, 1800000000u, 1u);  /* a lower maximum */
    check_target(0, 3000000000u, HIGH_HZ, 0u);      /* never an overclock */
    check_target(0, 0u, HIGH_HZ, 0u);               /* not reported */
    check_target(-1, 1800000000u, HIGH_HZ, 0u);     /* not readable */
}

static void test_boost_fast_clock_is_left_alone(void)
{
    static const uint32_t rates[] = { HIGH_HZ, 2600000000u };
    for (uint32_t i = 0; i < 2u; i++) {
        setup_clock();
        clk.hz = rates[i];
        const uint32_t token = cpu_boost_begin();
        TEST_ASSERT_TRUE(clk_stays(rates[i]));
        cpu_boost_end(token);
        TEST_ASSERT_TRUE(clk_stays(rates[i]));
        TEST_ASSERT_EQUAL_UINT32(0u, clk.sets);
        TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    }
}

/* ---- The governor ---- */

static void kill_governor(void)
{
    struct task *g = cpu_boost_governor_for_test();
    TEST_ASSERT_NOT_NULL(g);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(g, g->generation));
    TEST_ASSERT_FALSE(status().governor_alive);
}

static void test_boost_survives_a_killed_governor(void)
{
    setup_prompt();
    start_raised_prompt(job_entry);
    kill_governor();
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(job.task, job.generation));
    TEST_ASSERT_TRUE(clk_stays(HIGH_HZ));   /* nobody there to restore it */
    cpu_boost_keepalive();
    TEST_ASSERT_TRUE(status().governor_alive);
    after_kill("governor and prompt killed");
    /* Alive: the next call starts no second one. */
    struct task *g = cpu_boost_governor_for_test();
    cpu_boost_keepalive();
    TEST_ASSERT_TRUE(cpu_boost_governor_for_test() == g);
    teardown_prompt();
}

/* On a secondary it could be lost with its CPU, or with that CPU's run queue,
 * and would look alive for ever. CPU 0 is never powered off. */
static void test_boost_governor_stays_on_cpu_0(void)
{
    setup_clock();
    for (uint32_t i = 0; i < 2u; i++) {
        struct task *g = cpu_boost_governor_for_test();
        TEST_ASSERT_NOT_NULL(g);
        TEST_ASSERT_EQUAL_UINT32(0u, g->cpu_affinity);
        const uint32_t token = cpu_boost_begin();
        TEST_ASSERT_TRUE(wait_clk("raised", HIGH_HZ));
        cpu_boost_end(token);
        ASSERT_RESTORED("governor on CPU 0");
        TEST_ASSERT_FALSE(clk.other_cpu);
        /* So does the one that replaces it. */
        kill_governor();
        cpu_boost_keepalive();
    }
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static void test_boost_governor_killed_during_a_clock_call(void)
{
    /* In the raise, with the holder still there. */
    setup_clock();
    clk.hold_set = true;
    const uint32_t token = cpu_boost_begin();
    TEST_ASSERT_TRUE(wait_flag("governor in the raise", &clk.in_set));
    kill_governor();
    clk.in_set = false;
    clk.hold_set = false;
    cpu_boost_keepalive();
    TEST_ASSERT_TRUE(wait_clk("raised by the new governor", HIGH_HZ));

    /* In the restore. */
    clk.hold_set = true;
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(wait_flag("governor in the restore", &clk.in_set));
    kill_governor();
    clk.in_set = false;
    clk.hold_set = false;
    TEST_ASSERT_TRUE(status().raised);
    cpu_boost_keepalive();
    ASSERT_RESTORED("restore by the new governor");
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());

    /* In the raise, after the clock changed and before the call returned.
     * The prompt ends before there is a new governor. */
    setup_clock();
    clk.hold_applied = true;
    const uint32_t last = cpu_boost_begin();
    TEST_ASSERT_TRUE(wait_clk("governor after the change", HIGH_HZ));
    kill_governor();
    clk.hold_applied = false;
    cpu_boost_end(last);
    cpu_boost_keepalive();
    ASSERT_RESTORED("raise the killed governor did not finish");
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* ---- What it costs ---- */

/* The clock calls belong to the prompt, not to its tokens: maximum, rate,
 * set, read back; set, read back. */
static void test_boost_makes_no_call_per_token(void)
{
    setup_prompt();
    job.max_tokens = 300u;
    job.block = true;
    start_raised_prompt(job_entry);
    job.block = false;
    TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    TEST_ASSERT_EQUAL_UINT32(300u, job.tokens);
    ASSERT_RESTORED("long prompt");
    TEST_ASSERT_EQUAL_UINT32(6u, clk.calls);
    teardown_prompt();
}

static void test_boost_without_a_backend(void)
{
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    TEST_ASSERT_EQUAL_UINT32(0u, cpu_boost_begin());
    cpu_boost_end(0);
    cpu_boost_keepalive();
    const struct cpu_boost_status s = status();
    TEST_ASSERT_FALSE(s.available);
    TEST_ASSERT_FALSE(s.governor_alive);
    TEST_ASSERT_EQUAL_UINT32(0u, s.holders);
}

/* ---- Two clocks with a low rate of their own, as on the Jetson (#39) ---- */

#define GPU     0u
#define EMC     1u
#define JET_HOLD_MS     60u
#define JET_LONG_HOLD_MS 120u   /* where a late wake-up must not outlast it */

static const uint32_t jet_low[2] = { CPU_BOOST_GPU_LOW_HZ, CPU_BOOST_EMC_LOW_HZ };
static const uint32_t jet_high[2] = { CPU_BOOST_GPU_HIGH_HZ, CPU_BOOST_EMC_HIGH_HZ };

/* The third one is for the busy-CPU tests further down. */
#define CPUS    2u

static struct jet_clock {
    volatile uint32_t asked;       /* the rate it was last asked for */
    volatile int set_rc;            /* set fails and changes nothing */
    volatile bool ignores;          /* set succeeds and changes nothing */
    volatile uint32_t reads;        /* what it reads, whatever was asked; 0:
                                     * what was asked */
    volatile int get_rc;
    volatile uint32_t sets;
    volatile uint32_t failed_sets;
    volatile bool hold_set;
    volatile bool in_set;
    volatile uint64_t set_at;
    volatile uint32_t gets;
} jet[3];

/* Which clock was set, in order: the first 16. */
static volatile uint32_t jet_order[16];
static volatile uint32_t jet_sets;
static volatile bool jet_other_cpu;

/* BPMP answers with a rate from its own table, not the one asked for. */
static uint32_t jet_real_hz(uint32_t asked)
{
    return asked - asked / 500u;
}

static int jet_get(uint32_t i, uint32_t *hz)
{
    jet[i].gets++;
    *hz = jet[i].reads != 0 ? jet[i].reads : jet_real_hz(jet[i].asked);
    return jet[i].get_rc;
}

static int jet_set(uint32_t i, uint32_t hz)
{
    struct jet_clock *c = &jet[i];
    c->in_set = true;
    hold_while(&c->hold_set);
    c->in_set = false;
    jet_other_cpu |= cpu_id() != (cpu_count > 1u ? 1u : 0u);
    if (jet_sets < 16u) {
        jet_order[jet_sets] = i;
    }
    c->set_at = timer_get_count();
    if (c->set_rc != 0 || c->ignores) {
        c->failed_sets++;
    } else {
        c->asked = hz;
    }
    c->sets++;
    jet_sets++;
    return c->set_rc;
}

static int jet_gpu_get(uint32_t *hz) { return jet_get(GPU, hz); }
static int jet_gpu_set(uint32_t hz) { return jet_set(GPU, hz); }
static int jet_emc_get(uint32_t *hz) { return jet_get(EMC, hz); }
static int jet_emc_set(uint32_t hz) { return jet_set(EMC, hz); }

static const struct cpu_boost_ops jet_gpu_ops = {
    .get_rate = jet_gpu_get, .set_rate = jet_gpu_set,
};
static const struct cpu_boost_ops jet_emc_ops = {
    .get_rate = jet_emc_get, .set_rate = jet_emc_set,
};
static const struct cpu_boost_domain jet_domains[] = {
    { "GPU", CPU_BOOST_GPU_HIGH_HZ, CPU_BOOST_GPU_LOW_HZ, &jet_gpu_ops, false, false },
    { "EMC", CPU_BOOST_EMC_HIGH_HZ, CPU_BOOST_EMC_LOW_HZ, &jet_emc_ops, true, false },
};

static bool jet_are(void *ctx)
{
    const uint32_t *want = ctx;
    return jet[GPU].asked == want[GPU] && jet[EMC].asked == want[EMC];
}

static bool jet_settled_low(void *ctx)
{
    (void)ctx;
    return jet_are((void *)(uintptr_t)jet_low) && !status().raised;
}

static bool jet_all_high(void *ctx)
{
    (void)ctx;
    return status().all_high;
}

static bool wait_jet_low(const char *what)
{
    return test_wait_until(what, jet_settled_low, NULL, TEST_WAIT_S(3)) >= 0;
}

static bool wait_jet_high(const char *what)
{
    return test_wait_until(what, jet_all_high, NULL, TEST_WAIT_S(3)) >= 0 &&
           jet_are((void *)(uintptr_t)jet_high);
}

/* Boot left both clocks high; the governor has just been started. */
static void setup_jet_at_boot(uint32_t hold_ms)
{
    static struct cpu_boost_config cfg;
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    memset(jet, 0, sizeof(jet));
    jet_sets = 0;
    jet_other_cpu = false;
    jet[GPU].asked = jet_high[GPU];
    jet[EMC].asked = jet_high[EMC];
    cfg = (struct cpu_boost_config){
        .domains = jet_domains, .count = 2u, .uses = CPU_BOOST_USE_ALL,
        .hold_ms = hold_ms, .cpu = cpu_count > 1u ? 1u : 0u,
    };
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_start(&cfg));
}

static void setup_jet(void)
{
    setup_jet_at_boot(JET_HOLD_MS);
    TEST_ASSERT_TRUE(wait_jet_low("lowered after boot"));
    jet_sets = 0;
}

/* The new holder's token, 0 if the clocks did not rise for it. */
static uint32_t begin_jet(enum cpu_boost_use use)
{
    const uint32_t token = cpu_boost_begin_for(use);
    return token != 0u && wait_jet_high("both clocks raised") ? token : 0u;
}

static uint32_t ms_between(uint64_t from, uint64_t to)
{
    return (uint32_t)((to - from) * 1000u / timer_get_frequency());
}

/* Boot runs at the high rates; the governor lowers both once, after the
 * hold, the EMC first. */
static void test_jet_lowers_after_boot(void)
{
    const uint64_t t0 = timer_get_count();
    setup_jet_at_boot(JET_HOLD_MS);
    TEST_ASSERT_TRUE(wait_jet_low("lowered after boot"));
    TEST_ASSERT_TRUE(ms_between(t0, jet[EMC].set_at) >= JET_HOLD_MS);
    TEST_ASSERT_EQUAL_UINT32(2u, jet_sets);
    TEST_ASSERT_EQUAL_UINT32(EMC, jet_order[0]);
    TEST_ASSERT_EQUAL_UINT32(GPU, jet_order[1]);
    TEST_ASSERT_EQUAL_UINT32(0u, status().raises);
    TEST_ASSERT_EQUAL_UINT32(0u, status().warnings);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static void test_jet_raises_gpu_first_and_lowers_it_last(void)
{
    static const enum cpu_boost_use uses[] = {
        CPU_BOOST_PROMPT_CPU, CPU_BOOST_PROMPT_GPU, CPU_BOOST_ONNX, CPU_BOOST_CHECK,
    };
    setup_jet();
    for (uint32_t i = 0; i < 4u; i++) {
        jet_sets = 0;
        const uint32_t token = begin_jet(uses[i]);
        TEST_ASSERT_TRUE(token != 0u);
        cpu_boost_end(token);
        TEST_ASSERT_TRUE(wait_jet_low("lowered"));
        TEST_ASSERT_EQUAL_UINT32(4u, jet_sets);
        TEST_ASSERT_EQUAL_UINT32(GPU, jet_order[0]);
        TEST_ASSERT_EQUAL_UINT32(EMC, jet_order[1]);
        TEST_ASSERT_EQUAL_UINT32(EMC, jet_order[2]);
        TEST_ASSERT_EQUAL_UINT32(GPU, jet_order[3]);
    }
    TEST_ASSERT_FALSE(jet_other_cpu);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A platform that raises for CPU prompts only (Pi 5) refuses the rest. */
static void test_boost_other_uses_are_refused(void)
{
    setup_clock();
    TEST_ASSERT_EQUAL_UINT32(0u, cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU));
    TEST_ASSERT_EQUAL_UINT32(0u, cpu_boost_begin_for(CPU_BOOST_ONNX));
    TEST_ASSERT_EQUAL_UINT32(0u, cpu_boost_begin_for(CPU_BOOST_CHECK));
    TEST_ASSERT_EQUAL_UINT32(0u, cpu_boost_begin_for(CPU_BOOST_LOAD));
    TEST_ASSERT_EQUAL_UINT32(0u, status().begun);
    TEST_ASSERT_TRUE(clk_stays(BASE_HZ));
    TEST_ASSERT_EQUAL_UINT32(0u, clk.calls);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* Every way a prompt can end, with both clocks. `reaped` tells who ended the
 * holder: the prompt, or the governor after a kill. */
enum jet_exit { END, ERROR_RETURN, SLM_STOP, CTRL_C, DISCONNECT, SHELL_KILL, RAW_KILL };

static void check_jet_exit(enum jet_exit how, const char *what)
{
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    load_prompt();              /* a holder too, so before the governor */
    setup_jet();
    setup_shell_io();
    job.block = how == END;
    if (how == ERROR_RETURN) {
        TEST_ASSERT_TRUE(run_failing_prompt());
        TEST_ASSERT_EQUAL_UINT32(1u, status().begun);
    } else {
        job.max_tokens = how == END ? 5u : 0u;
        start_job(how == CTRL_C || how == DISCONNECT ? shell_job_entry : job_entry);
        TEST_ASSERT_TRUE_MESSAGE(wait_jet_high("raised for the prompt"), what);
        TEST_ASSERT_EQUAL_UINT32(1u, status().holders);
    }
    switch (how) {
    case END:
        job.block = false;
        break;
    case ERROR_RETURN:
        break;
    case SLM_STOP:
        TEST_ASSERT_EQUAL_INT(0, shell_execute("slm stop 0"));
        break;
    case CTRL_C:
        io_ctrl_c = true;
        break;
    case DISCONNECT:
        io_closed = true;
        break;
    case SHELL_KILL:
        TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill_deferring(job.task, job.generation));
        break;
    case RAW_KILL:
        TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(job.task, job.generation));
        break;
    }
    const bool low = wait_jet_low(what);
    if (how == SHELL_KILL || how == RAW_KILL) {
        TEST_ASSERT_TRUE(test_wait_until("killed prompt reclaimed", job_task_is_gone,
                                         NULL, TEST_WAIT_S(3)) >= 0);
        (void)rust_slm_test_abandon_prompt(job.session);
    } else if (how != ERROR_RETURN) {
        TEST_ASSERT_TRUE(wait_flag("prompt done", &job.done));
    }
    TEST_ASSERT_TRUE_MESSAGE(low, what);
    TEST_ASSERT_EQUAL_UINT32(0u, status().holders);
    TEST_ASSERT_EQUAL_UINT32(how == RAW_KILL ? 1u : 0u, status().reaped);
    teardown_prompt();
}

static void test_jet_lowers_after_every_prompt_exit(void)
{
    check_jet_exit(END, "last token");
    check_jet_exit(ERROR_RETURN, "failed prompt");
    check_jet_exit(SLM_STOP, "slm stop");
    check_jet_exit(CTRL_C, "Ctrl-C");
    check_jet_exit(DISCONNECT, "connection closed");
    check_jet_exit(SHELL_KILL, "kill, deferred");
    check_jet_exit(RAW_KILL, "kill, at once");
}

/* Prompts closer together than the hold switch nothing in between, and the
 * hold counts from the end of the last one. */
static void test_jet_back_to_back_prompts_keep_the_clocks(void)
{
    setup_jet_at_boot(JET_LONG_HOLD_MS);
    TEST_ASSERT_TRUE(wait_jet_low("lowered after boot"));
    uint32_t token = begin_jet(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(token != 0u);
    jet_sets = 0;
    for (uint32_t i = 0; i < 6u; i++) {
        cpu_boost_end(token);
        task_sleep_ms(JET_LONG_HOLD_MS / 4u);
        token = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
        task_sleep_ms(JET_LONG_HOLD_MS / 4u);
    }
    TEST_ASSERT_EQUAL_UINT32(0u, jet_sets);
    const uint64_t t0 = timer_get_count();
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(wait_jet_low("lowered after the last"));
    TEST_ASSERT_TRUE(ms_between(t0, jet[EMC].set_at) >= JET_LONG_HOLD_MS);
    TEST_ASSERT_EQUAL_UINT32(2u, jet_sets);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static bool jet_raise_failed(void *ctx)
{
    return status().raise_failures >= *(const uint32_t *)ctx;
}

static bool jet_emc_is_high(void *ctx)
{
    (void)ctx;
    return jet[EMC].asked == jet_high[EMC];
}

/* The EMC refuses: the GPU goes up without it, both come back, and the log
 * has one line for two prompts. */
static void test_jet_one_clock_fails_to_rise(void)
{
    setup_jet();
    for (uint32_t i = 1; i <= 2u; i++) {
        uint32_t failures = status().raise_failures + 1u;
        jet[EMC].set_rc = -1;
        const uint32_t token = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
        TEST_ASSERT_TRUE(test_wait_until("EMC raise failed", jet_raise_failed, &failures,
                                         TEST_WAIT_S(3)) >= 0);
        TEST_ASSERT_EQUAL_UINT32(jet_high[GPU], jet[GPU].asked);
        TEST_ASSERT_EQUAL_UINT32(jet_low[EMC], jet[EMC].asked);
        TEST_ASSERT_FALSE(status().all_high);
        jet[EMC].set_rc = 0;
        cpu_boost_end(token);
        TEST_ASSERT_TRUE(wait_jet_low("both restored"));
        task_sleep_ms(JET_HOLD_MS);
    }
    TEST_ASSERT_EQUAL_UINT32(1u, status().warnings);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A benchmark of short inferences does not try a raise that fails once per
 * inference, only after the back-off: at most 0, 20, 60, 140 and 300 ms. */
static void test_jet_failing_raise_is_not_tried_per_inference(void)
{
    setup_jet_at_boot(5000u);
    jet[EMC].asked = jet_low[EMC];
    jet[EMC].set_rc = -1;
    for (uint32_t i = 0; i < 20u; i++) {
        const uint32_t token = cpu_boost_begin_for(CPU_BOOST_ONNX);
        task_sleep_ms(2);
        cpu_boost_end(token);
        task_sleep_ms(2);
    }
    TEST_ASSERT_TRUE(jet[EMC].sets >= 1u && jet[EMC].sets <= 6u);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* `bad` is how clock `i` fails to come down: it is tried again, with one line
 * in the log, and the other clock is down meanwhile. */
static void check_jet_failed_restore(uint32_t i, struct jet_clock bad, const char *what)
{
    setup_jet();
    const uint32_t token = begin_jet(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(token != 0u);
    jet[i].set_rc = bad.set_rc;
    jet[i].get_rc = bad.get_rc;
    jet[i].ignores = bad.ignores;
    jet[i].reads = bad.reads;
    cpu_boost_end(token);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("two failed restores", two_restore_failures,
                                             NULL, TEST_WAIT_S(3)) >= 0, what);
    TEST_ASSERT_EQUAL_UINT32(jet_low[1u - i], jet[1u - i].asked);
    TEST_ASSERT_TRUE(status().raised);
    TEST_ASSERT_TRUE(status().retry_ms != 0u);
    jet[i].set_rc = 0;
    jet[i].get_rc = 0;
    jet[i].ignores = false;
    jet[i].reads = 0;
    TEST_ASSERT_TRUE_MESSAGE(wait_jet_low("restored in the end"), what);
    TEST_ASSERT_EQUAL_UINT32(1u, status().warnings);
    TEST_ASSERT_EQUAL_UINT32(0u, status().retry_ms);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* The GPU has to read its low rate. */
static void test_jet_failed_restore_is_retried(void)
{
    check_jet_failed_restore(GPU, (struct jet_clock){ .ignores = true }, "GPU stays high");
}

/* The EMC's low rate is a floor. A refused floor is a failure even though the
 * clock reads above it, and so are a failed readback and a rate below it. */
static void test_jet_refused_floor_is_retried(void)
{
    check_jet_failed_restore(EMC, (struct jet_clock){ .set_rc = -1 }, "floor refused");
    check_jet_failed_restore(EMC, (struct jet_clock){ .get_rc = -1 }, "readback failed");
    check_jet_failed_restore(EMC, (struct jet_clock){ .reads = 102000000u }, "below the floor");
}

/* BPMP accepts the floor and keeps the EMC higher for a while (#39): that is
 * a lowered clock. No warning, no second try, no extra change. */
static void test_jet_clock_above_its_floor_is_lowered(void)
{
    setup_jet();
    const uint32_t token = begin_jet(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(token != 0u);
    jet_sets = 0;
    jet[EMC].reads = 2133000000u;
    TEST_ASSERT_EQUAL_STRING("", clocks_emc_note(jet[EMC].reads));
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(wait_jet_low("floor lowered"));
    task_sleep_ms(3u * JET_HOLD_MS);
    TEST_ASSERT_EQUAL_UINT32(2u, jet_sets);
    TEST_ASSERT_EQUAL_UINT32(0u, status().restore_failures);
    TEST_ASSERT_EQUAL_UINT32(0u, status().warnings);
    TEST_ASSERT_NOT_NULL(strstr(clocks_emc_note(jet[EMC].reads), "still holds the memory"));
    TEST_ASSERT_EQUAL_STRING("", clocks_emc_note(CPU_BOOST_EMC_LOW_HZ));

    /* Raising is not done until the high rate is read. */
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_ERR_CLOCK, cpu_boost_set_mode(CPU_BOOST_FIXED));
    jet[EMC].reads = 0;             /* it came down */
    TEST_ASSERT_TRUE(wait_jet_low("lowered again"));
    TEST_ASSERT_EQUAL_UINT32(0u, status().restore_failures);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* Fixed mode: both high when it returns, and no holder moves them. */
static void test_jet_fixed_mode_ignores_holders(void)
{
    setup_jet();
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_set_mode(CPU_BOOST_FIXED));
    TEST_ASSERT_TRUE(jet_are((void *)(uintptr_t)jet_high));
    struct cpu_boost_status s = status();
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_FIXED, s.mode);
    TEST_ASSERT_TRUE(s.all_high);
    TEST_ASSERT_EQUAL_UINT32(0u, s.changes);
    jet_sets = 0;
    for (uint32_t i = 0; i < 2u; i++) {
        cpu_boost_end(cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU));
        task_sleep_ms(2u * JET_HOLD_MS);
    }
    TEST_ASSERT_EQUAL_UINT32(0u, jet_sets);
    TEST_ASSERT_EQUAL_UINT32(0u, status().changes);
    cpu_boost_count_change();       /* emc_hold.c found a drop */
    TEST_ASSERT_EQUAL_UINT32(1u, status().changes);

    TEST_ASSERT_EQUAL_INT(0, cpu_boost_set_mode(CPU_BOOST_AUTO));
    TEST_ASSERT_TRUE(wait_jet_low("lowered after fixed mode"));
    TEST_ASSERT_EQUAL_UINT32(2u, status().changes);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* Left in the middle of a prompt: the clocks stay up for it, then go down. */
static void test_jet_fixed_mode_left_during_a_prompt(void)
{
    setup_jet();
    const uint32_t token = begin_jet(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(token != 0u);
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_set_mode(CPU_BOOST_FIXED));
    jet_sets = 0;
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_set_mode(CPU_BOOST_AUTO));
    task_sleep_ms(2u * JET_HOLD_MS);
    TEST_ASSERT_EQUAL_UINT32(0u, jet_sets);
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(wait_jet_low("lowered after the prompt"));
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A clock that does not follow: fixed mode says so and is not set. */
static void test_jet_fixed_mode_that_fails(void)
{
    setup_jet();
    jet[EMC].ignores = true;
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_ERR_CLOCK, cpu_boost_set_mode(CPU_BOOST_FIXED));
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_AUTO, status().mode);
    jet[EMC].ignores = false;
    TEST_ASSERT_TRUE(wait_jet_low("lowered after the failure"));
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* Manual mode: the rate stays through holders; leaving it settles both. */
static void test_jet_manual_mode_changes_nothing(void)
{
    setup_jet();
    uint32_t got = 0;
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_ERR_NONE, cpu_boost_set_manual("CPU", 1u, &got));
    jet[EMC].set_rc = -1;
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_ERR_CLOCK,
                          cpu_boost_set_manual("EMC", 1600000000u, &got));
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_AUTO, status().mode);
    jet[EMC].set_rc = 0;
    TEST_ASSERT_TRUE(wait_jet_low("still automatic"));

    TEST_ASSERT_EQUAL_INT(0, cpu_boost_set_manual("EMC", 1600000000u, &got));
    TEST_ASSERT_EQUAL_UINT32(jet_real_hz(1600000000u), got);
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_MANUAL, status().mode);
    jet_sets = 0;
    const uint32_t token = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
    task_sleep_ms(2u * JET_HOLD_MS);
    TEST_ASSERT_EQUAL_UINT32(0u, jet_sets);
    TEST_ASSERT_EQUAL_UINT32(0u, status().changes);
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_set_mode(CPU_BOOST_AUTO));
    TEST_ASSERT_TRUE(wait_jet_high("raised for the prompt that runs"));
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(wait_jet_low("lowered after manual mode"));

    TEST_ASSERT_EQUAL_INT(0, cpu_boost_set_manual("EMC", 1600000000u, &got));
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_set_mode(CPU_BOOST_AUTO));
    TEST_ASSERT_TRUE(wait_jet_low("lowered with nothing running"));
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static volatile int asker_rc;

static void asker_entry(void *arg)
{
    (void)arg;
    asker_rc = cpu_boost_set_mode(CPU_BOOST_FIXED);
    job.done = true;
}

/* The governor killed with the clocks up, and in the middle of a request:
 * the next one finishes both. */
static void test_jet_killed_governor_is_replaced(void)
{
    setup_jet();
    const uint32_t token = begin_jet(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(token != 0u);
    kill_governor();
    cpu_boost_end(token);
    task_sleep_ms(2u * JET_HOLD_MS);
    TEST_ASSERT_TRUE(jet_are((void *)(uintptr_t)jet_high));
    cpu_boost_keepalive();
    TEST_ASSERT_TRUE(wait_jet_low("lowered by the new governor"));

    memset(&job, 0, sizeof(job));
    asker_rc = -99;
    jet[EMC].hold_set = true;
    start_job(asker_entry);
    TEST_ASSERT_TRUE(wait_flag("governor in the request", &jet[EMC].in_set));
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_ERR_BUSY, cpu_boost_set_mode(CPU_BOOST_AUTO));
    kill_governor();
    jet[EMC].in_set = false;
    jet[EMC].hold_set = false;
    cpu_boost_keepalive();
    TEST_ASSERT_TRUE(wait_flag("request answered", &job.done));
    TEST_ASSERT_EQUAL_INT(0, asker_rc);
    TEST_ASSERT_TRUE(jet_are((void *)(uintptr_t)jet_high));
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_FIXED, status().mode);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* The fan task, which calls the keepalive, runs before cpu_boost_start() has
 * made the governor: starting one there would leave two. */
static void test_jet_keepalive_waits_for_the_first_governor(void)
{
    setup_jet();
    kill_governor();
    cpu_boost_forget_governor_for_test();
    TEST_ASSERT_TRUE(status().available);
    cpu_boost_keepalive();
    TEST_ASSERT_NULL(cpu_boost_governor_for_test());
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

static bool governor_slot_is_free(void *ctx)
{
    return job.task->generation != *(const uint32_t *)ctx;
}

static void never_run_entry(void *arg)
{
    (void)arg;
}

/* No task slot for the new governor: the next keepalive tries again. */
static void test_jet_failed_respawn_is_tried_again(void)
{
    static struct task *held[MAX_TASKS];
    setup_jet();
    job.task = cpu_boost_governor_for_test();
    TEST_ASSERT_NOT_NULL(job.task);
    uint32_t generation = job.task->generation;
    kill_governor();
    TEST_ASSERT_TRUE(test_wait_until("governor's slot free", governor_slot_is_free,
                                     &generation, TEST_WAIT_S(3)) >= 0);
    uint32_t n = 0;
    while (n < MAX_TASKS && (held[n] = task_create("boost_fill", never_run_entry, NULL)) != NULL) {
        n++;
    }
    cpu_boost_keepalive();
    const bool failed = cpu_boost_governor_for_test() == NULL;
    for (uint32_t i = 0; i < n; i++) {
        scheduler_terminate_task(held[i]);
        task_destroy(held[i]);
    }
    TEST_ASSERT_TRUE(failed);
    cpu_boost_keepalive();
    TEST_ASSERT_NOT_NULL(cpu_boost_governor_for_test());
    const uint32_t token = begin_jet(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(token != 0u);
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* The governor's CPU is not running: refused, and tried again (#1692). */
static void test_jet_respawn_waits_for_its_cpu(void)
{
    if (!cpu_is_online(1)) {
        TEST_IGNORE_MESSAGE("needs a second CPU");
        return;
    }
    setup_jet();                /* its governor is pinned to CPU 1 */
    kill_governor();
    smp_set_cpu_online(1, false);
    cpu_boost_keepalive();
    const bool refused = cpu_boost_governor_for_test() == NULL;
    smp_set_cpu_online(1, true);
    cpu_boost_keepalive();
    TEST_ASSERT_TRUE(refused);
    TEST_ASSERT_NOT_NULL(cpu_boost_governor_for_test());
    const uint32_t token = begin_jet(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(token != 0u);
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* A prompt that finds the clocks low wakes the governor, whose next look is a
 * minute away here. */
static void test_jet_does_not_wait_for_the_next_look(void)
{
    cpu_boost_set_period_for_test(60000u);
    setup_jet();
    /* Let the governor go to sleep after the lowering. */
    task_sleep_ms(30);
    const uint32_t token = begin_jet(CPU_BOOST_PROMPT_GPU);
    cpu_boost_end(token);
    cpu_boost_set_period_for_test(TEST_PERIOD_MS);
    TEST_ASSERT_TRUE(token != 0u);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* Loading an ONNX model is one holder, and so is each inference. */
static void test_jet_onnx_inference_is_a_holder(void)
{
    setup_jet();
    const int idx = rust_model_load_builtin_mnist();
    TEST_ASSERT_TRUE(idx >= 0);
    const struct cpu_boost_status loaded = status();
    const int digit = rust_infer_classify((uint32_t)idx);
    const struct cpu_boost_status one = status();
    const int bench = rust_infer_bench((uint32_t)idx, 5u);
    const uint32_t begun = status().begun;
    (void)rust_model_unload((uint32_t)idx);
    TEST_ASSERT_EQUAL_UINT32(1u, loaded.begun);
    TEST_ASSERT_EQUAL_UINT32(0u, loaded.holders);
    TEST_ASSERT_EQUAL_UINT32(2u, one.begun);
    TEST_ASSERT_EQUAL_UINT32(0u, one.holders);
    TEST_ASSERT_TRUE(begun >= 7u);
    TEST_ASSERT_TRUE(digit >= 0);
    TEST_ASSERT_EQUAL_INT(0, bench);
    TEST_ASSERT_TRUE(wait_jet_low("lowered after the inferences"));
    TEST_ASSERT_TRUE(status().raises >= 1u);
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* The GPU checks hold the clocks too; without a GPU they end at once. */
static void test_jet_gpu_checks_are_holders(void)
{
    static const char *const cmds[] = {
        "slm outcheck 9", "slm gpu opcheck 9", "slm gpu actdiff 9", "slm gpu smoke 1",
        "slm gpu profile 9",
    };
    setup_jet();
    for (uint32_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        (void)shell_execute(cmds[i]);
        TEST_ASSERT_TRUE_MESSAGE(status().begun == i + 1u, cmds[i]);
        TEST_ASSERT_EQUAL_UINT32(0u, status().holders);
    }
    TEST_ASSERT_TRUE(wait_jet_low("lowered after the checks"));
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* ---- The `clocks` command ---- */

static char clocks_out[2048];
static size_t clocks_len;

static void clocks_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && clocks_len + 1u < sizeof(clocks_out); i++) {
        clocks_out[clocks_len++] = buf[i];
    }
    clocks_out[clocks_len] = '\0';
}

static const char *clocks_args[2];
static const char *shell_line;      /* run this instead */

/* cmd_clocks() itself: only the Jetson's shell has the command. */
static void clocks_entry(void *arg)
{
    (void)arg;
    char words[3][12] = { "clocks" };
    char *argv[3] = { words[0], words[1], words[2] };
    int argc = 1;
    for (uint32_t i = 0; i < 2u && clocks_args[i] != NULL; i++) {
        strncpy(words[argc], clocks_args[i], sizeof(words[0]) - 1u);
        argc++;
    }
    struct shell_session *s = shell_session_alloc();
    if (s != NULL) {
        s->io = &fake_io;
        shell_session_bind(task_current(), s);
        if (shell_line != NULL) {
            shell_rc = shell_execute(shell_line);
        } else if (argc > 1 && strcmp(argv[1], "ndiv") == 0) {
            shell_rc = clocks_cpu_ndiv(argc, argv);     /* `cpu ndiv` */
        } else {
            shell_rc = cmd_clocks(argc, argv);
        }
        shell_session_unbind(task_current());
        s->io = NULL;
        shell_session_free(s);
    }
    job.done = true;
}

/* Sleep, and let CPU 0 count as idle for the busy-CPU rule. On the Pi 5 and on
 * x86-64 hardware it never idles here: the shell polls the UART with yield().
 * On QEMU and the Jetson the shell sleeps (input_wait.h), so CPU 0's own idle
 * time is counted as well; cpu_is_busy() takes more idle time than the window
 * as no load. Either way these tests cannot see CPU 0's load. */
static void quiet_sleep_ms(uint32_t ms)
{
    const uint64_t t0 = timer_get_count();
    uint64_t last = t0, now;
    do {
        task_sleep_ms(3);
        now = timer_get_count();
        sched_diag[0].idle_time += now - last;
        last = now;
    } while (now - t0 < timer_get_frequency() * ms / 1000u);
}

/* In a task and a shell session of its own, for the output. */
static int run_clocks(const char *verb, const char *value)
{
    clocks_len = 0;
    clocks_out[0] = '\0';
    clocks_args[0] = verb;
    clocks_args[1] = value;
    memset(&job, 0, sizeof(job));
    setup_shell_io();
    fake_io.write = clocks_write;
    job.task = task_create("clocks_cmd", clocks_entry, NULL);
    if (job.task == NULL) {
        return -99;
    }
    scheduler_add_task(job.task);
    for (uint32_t i = 0; i < 1000u && !job.done; i++) {
        quiet_sleep_ms(3);
    }
    return job.done ? shell_rc : -99;
}

static int run_stats(void)
{
    shell_line = "slm stats 0 --gpu";
    const int rc = run_clocks(NULL, NULL);
    shell_line = NULL;
    return rc;
}

/* `slm stats --gpu` after an inference: the rates its raise reached, not the
 * ones now, which read 0 here. Without a raise that worked, it says so and
 * names the clock. */
static void test_jet_stats_use_the_rate_reached(void)
{
    static const char note[] = "clock was read for the last inference";
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    load_prompt();              /* a holder too, so before the governor */
    setup_jet();
    TEST_ASSERT_EQUAL_INT(0, run_stats());
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "no raised EMC or GPC clock was read"));

    const uint32_t token = begin_jet(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(token != 0u);
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(wait_jet_low("lowered"));
    TEST_ASSERT_EQUAL_INT(0, run_stats());
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "EMC 3192 MHz, GPC 1017 MHz"));
    TEST_ASSERT_NULL(strstr(clocks_out, note));

    /* The EMC refuses: the last inference had only the GPU raised. */
    uint32_t failures = 1;
    jet[EMC].set_rc = -1;
    const uint32_t second = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(test_wait_until("EMC raise failed", jet_raise_failed, &failures,
                                     TEST_WAIT_S(3)) >= 0);
    jet[EMC].set_rc = 0;
    cpu_boost_end(second);
    TEST_ASSERT_TRUE(wait_jet_low("both restored"));
    TEST_ASSERT_EQUAL_INT(0, run_stats());
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "EMC 0 MHz, GPC 1017 MHz"));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "no raised EMC clock was read"));

    /* And the GPU refuses. */
    failures = status().raise_failures + 1u;
    jet[GPU].set_rc = -1;
    const uint32_t third = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
    TEST_ASSERT_TRUE(test_wait_until("GPU raise failed", jet_raise_failed, &failures,
                                     TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_TRUE(test_wait_until("EMC raised", jet_emc_is_high, NULL, TEST_WAIT_S(3)) >= 0);
    task_sleep_ms(5);           /* and read back */
    jet[GPU].set_rc = 0;
    cpu_boost_end(third);
    TEST_ASSERT_TRUE(wait_jet_low("both restored"));
    TEST_ASSERT_EQUAL_INT(0, run_stats());
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "EMC 3192 MHz, GPC 0 MHz"));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "no raised GPC clock was read"));

    /* The rate now is the answer in the other modes and for other clocks. */
    uint64_t hz = 5u;
    TEST_ASSERT_TRUE(cpu_boost_prompt_rate("CPU", &hz));
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_set_mode(CPU_BOOST_FIXED));
    TEST_ASSERT_TRUE(cpu_boost_prompt_rate("EMC", &hz));
    TEST_ASSERT_EQUAL_UINT64(5u, hz);
    teardown_prompt();
}

static void test_jet_clocks_command(void)
{
    setup_jet();
    TEST_ASSERT_EQUAL_INT(0, run_clocks(NULL, NULL));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "auto, "));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "clocks low"));

    TEST_ASSERT_EQUAL_INT(0, run_clocks("fixed", NULL));
    TEST_ASSERT_TRUE(jet_are((void *)(uintptr_t)jet_high));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "fixed, 0 clock changes"));

    TEST_ASSERT_EQUAL_INT(0, run_clocks("emc", "1600"));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "BPMP chose 1596 MHz"));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "manual, 0 clock changes"));
    jet[EMC].reads = jet_high[EMC];
    TEST_ASSERT_EQUAL_INT(0, run_clocks("emc", "1600"));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "now at 3199 MHz"));
    jet[EMC].reads = 0;

    /* Refused before the governor is asked. */
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("emc", "3200"));
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("emc", "0"));
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("slow", NULL));
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_MANUAL, status().mode);

    TEST_ASSERT_EQUAL_INT(0, run_clocks("auto", NULL));
    TEST_ASSERT_TRUE(wait_jet_low("lowered by clocks auto"));

    jet[GPU].set_rc = -1;
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("fixed", NULL));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "clocks fixed: FAILED"));
    jet[GPU].set_rc = 0;
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("fixed", NULL));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "not running"));
}

/* ---- Busy CPUs: three clocks, CPU and EMC follow them (#39) ---- */

/* Every wait below is quiet_sleep_ms(), or CPU 0 would be the busy one where
 * the shell polls without sleeping. */
#define BUSY_PERIOD_MS  40u     /* four ticks per window */
#define BUSY_HOLD_MS    60u
#define QUICK_PERIOD_MS 20u     /* where no CPU has to be found busy */
#define QUICK_HOLD_MS   40u
#define BUSY_CPU        2u      /* not CPU 0 (this task), not the governor's */

static int jet_cpu_get(uint32_t *hz) { return jet_get(CPUS, hz); }
static int jet_cpu_set(uint32_t hz) { return jet_set(CPUS, hz); }

static const struct cpu_boost_ops jet_cpu_ops = {
    .get_rate = jet_cpu_get, .set_rate = jet_cpu_set,
};
static const struct cpu_boost_domain busy_domains[] = {
    { "CPU", CPU_BOOST_CPU_HIGH_HZ, CPU_BOOST_CPU_LOW_HZ, &jet_cpu_ops, false, true },
    { "GPU", CPU_BOOST_GPU_HIGH_HZ, CPU_BOOST_GPU_LOW_HZ, &jet_gpu_ops, false, false },
    { "EMC", CPU_BOOST_EMC_HIGH_HZ, CPU_BOOST_EMC_LOW_HZ, &jet_emc_ops, true, true },
};

static const uint32_t ALL_LOW[3] = {
    CPU_BOOST_GPU_LOW_HZ, CPU_BOOST_EMC_LOW_HZ, CPU_BOOST_CPU_LOW_HZ,
};
static const uint32_t ALL_HIGH[3] = {
    CPU_BOOST_GPU_HIGH_HZ, CPU_BOOST_EMC_HIGH_HZ, CPU_BOOST_CPU_HIGH_HZ,
};
static const uint32_t CPU_EMC_HIGH[3] = {
    CPU_BOOST_GPU_LOW_HZ, CPU_BOOST_EMC_HIGH_HZ, CPU_BOOST_CPU_HIGH_HZ,
};

static bool rates_are(const uint32_t want[3])
{
    return jet[GPU].asked == want[GPU] && jet[EMC].asked == want[EMC] &&
           jet[CPUS].asked == want[CPUS];
}

static bool wait_rates(const uint32_t want[3])
{
    for (uint32_t i = 0; i < 1000u; i++) {
        if (rates_are(want)) {
            return true;
        }
        quiet_sleep_ms(3);
    }
    uart_printf("  rates: GPU %u EMC %u CPU %u, busy CPUs 0x%x\n", jet[GPU].asked,
                jet[EMC].asked, jet[CPUS].asked, status().busy_cpus);
    return false;
}

/* Three clocks at their high rates, as boot leaves them, and no governor yet. */
static struct cpu_boost_config busy_cfg;

static void set_busy_cfg(uint32_t period_ms, uint32_t hold_ms)
{
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    cpu_boost_set_period_for_test(period_ms);
    memset(jet, 0, sizeof(jet));
    memset(&job, 0, sizeof(job));
    for (uint32_t i = 0; i < 3u; i++) {
        jet[i].asked = ALL_HIGH[i];
    }
    jet_sets = 0;
    busy_cfg = (struct cpu_boost_config){
        .domains = busy_domains, .count = 3u, .uses = CPU_BOOST_USE_ALL,
        .hold_ms = hold_ms, .cpu = cpu_count > 1u ? 1u : 0u,
    };
}

/* `only_cpu`: the governor looks at no other CPU; MAX_CPUS: at all of them. */
static void setup_clocks_on(uint32_t period_ms, uint32_t hold_ms, uint32_t only_cpu)
{
    set_busy_cfg(period_ms, hold_ms);
    cpu_boost_simulate_for_test(&busy_cfg, only_cpu, 0);    /* 0: real time */
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_start(&busy_cfg));
    TEST_ASSERT_TRUE(wait_rates(ALL_LOW));
    quiet_sleep_ms(20);         /* the last one is read back */
    jet_sets = 0;
}

static void setup_clocks(uint32_t period_ms, uint32_t hold_ms)
{
    setup_clocks_on(period_ms, hold_ms, MAX_CPUS);
}

static void setup_busy(void)
{
    setup_clocks(BUSY_PERIOD_MS, BUSY_HOLD_MS);
}

static void teardown_busy(void)
{
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    cpu_boost_set_period_for_test(TEST_PERIOD_MS);
}

/* The work of a busy CPU: it computes, or it polls with yield(), or it computes
 * for `work_ms` of every SPIN_CYCLE_MS and sleeps. Not in `job`, which
 * run_clocks() uses. */
#define SPIN_CYCLE_MS   40u
static struct {
    volatile bool run;
    volatile bool yields;
    volatile uint32_t work_ms;      /* 0: all the time */
    volatile uint32_t per_tick_ms;  /* instead: this much for each 10 ms */
    struct task *task;
    uint32_t generation;
} spin;

static void spin_entry(void *arg)
{
    (void)arg;
    uint64_t t0 = timer_get_count(), due = t0;
    while (spin.run) {
        const uint32_t work_ms = spin.work_ms;
        if (spin.yields) {
            yield();
        }
        if (spin.per_tick_ms != 0) {
            timer_busy_wait_us(1000u * spin.per_tick_ms);
            due += timer_get_frequency() / TIMER_HZ;
            if (timer_get_count() < due) {
                task_sleep_ms(1);           /* to the next tick */
            } else if (spin.per_tick_ms * TIMER_HZ < 1000u) {
                due = timer_get_count();    /* no backlog from the time before */
            }
            continue;
        }
        if (work_ms != 0 && ms_between(t0, timer_get_count()) >= work_ms) {
            task_sleep_ms(SPIN_CYCLE_MS - work_ms);
            t0 = timer_get_count();
        }
    }
}

static void start_busy_task(bool yields)
{
    spin.yields = yields;
    spin.work_ms = 0;
    spin.per_tick_ms = 0;
    spin.run = true;
    spin.task = task_create("busy", spin_entry, NULL);
    TEST_ASSERT_NOT_NULL(spin.task);
    spin.generation = spin.task->generation;
    task_set_affinity(spin.task, BUSY_CPU);
    scheduler_add_task(spin.task);
}

/* CPU and EMC rise, the GPU does not, the EMC last; they come down after the
 * hold, whether the task ended or was killed in the middle of a look. `round`:
 * how many busy periods came right before this one. Each doubles the hold.
 *
 * If the clocks rose, but the busy task did not begin this period, or it was not
 * the only one, sets `disturbed` and judges nothing else (#1759). Does nothing
 * once that is set. Only the wait instruction counts as idle, so a virtual CPU
 * that the host takes away outside of it has a load, which raises the clocks and
 * doubles the next hold.
 * The same can shorten the time to the rise, which is not checked here:
 * test_busy_window() has the length of a window, on counts of its own. */
static bool disturbed;

static void check_busy(uint32_t round, bool yields, bool kill, const char *what)
{
    if (disturbed) {
        return;
    }
    const uint32_t hold_ms = BUSY_HOLD_MS << round;
    jet_sets = 0;
    const uint64_t t0 = timer_get_count();
    start_busy_task(yields);
    const bool rose = wait_rates(CPU_EMC_HIGH);
    const struct cpu_boost_status s = status();
    const bool too_soon = jet[CPUS].set_at < t0;
    quiet_sleep_ms(round == 0 ? hold_ms + 2u * BUSY_PERIOD_MS : 20u);
    const bool stayed = rates_are(CPU_EMC_HIGH);
    const uint32_t sets = jet_sets;
    const uint64_t t1 = timer_get_count();
    if (kill) {
        (void)task_kill(spin.task, spin.generation);
    } else {
        spin.run = false;
    }
    const bool fell = wait_rates(ALL_LOW);
    const struct cpu_boost_status end = status();
    const uint32_t all_sets = jet_sets;
    uint32_t start_cpus;
    const uint32_t starts = cpu_boost_busy_starts_for_test(&start_cpus);
    TEST_ASSERT_TRUE_MESSAGE(rose, what);
    if (too_soon || starts != round + 1u || start_cpus != 1u << BUSY_CPU) {
        uart_printf("  %s: disturbed, %u busy periods, the last from CPUs 0x%x%s\n", what,
                    starts, start_cpus, too_soon ? ", up before the task" : "");
        disturbed = true;
        return;
    }
    /* Others may count as well by now: the lower threshold holds. */
    TEST_ASSERT_TRUE_MESSAGE((s.busy_cpus & 1u << BUSY_CPU) != 0, what);
    TEST_ASSERT_EQUAL_UINT32(0u, s.holders);
    TEST_ASSERT_TRUE_MESSAGE(stayed, what);
    TEST_ASSERT_EQUAL_UINT32(2u, sets);
    TEST_ASSERT_EQUAL_UINT32(CPUS, jet_order[0]);
    TEST_ASSERT_EQUAL_UINT32(EMC, jet_order[1]);

    TEST_ASSERT_TRUE_MESSAGE(fell, what);
    /* The hold counts from the last look that found it busy. */
    TEST_ASSERT_TRUE_MESSAGE(end.busy_hold_ms == hold_ms, what);
    TEST_ASSERT_TRUE_MESSAGE(ms_between(t1, jet[EMC].set_at) >=
                             hold_ms - BUSY_PERIOD_MS - 20u, what);
    TEST_ASSERT_EQUAL_UINT32(4u, all_sets);
    TEST_ASSERT_EQUAL_UINT32(EMC, jet_order[2]);
    TEST_ASSERT_EQUAL_UINT32(CPUS, jet_order[3]);
    TEST_ASSERT_EQUAL_HEX32(0u, end.busy_cpus);
    TEST_ASSERT_EQUAL_UINT32(1u, jet[GPU].sets);        /* the lowering after boot */
    TEST_ASSERT_EQUAL_UINT32(0u, end.warnings);
}

/* With the governor task and real time; the rest of the rule is simulated
 * below. Disturbed rounds start again from the first, which has the short hold.
 * A governor that takes the wrong CPU for busy is disturbed every time. */
static void test_busy_cpu_raises_cpu_and_emc(void)
{
    if (cpu_count <= BUSY_CPU) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
    }
    uint32_t tries = 0;
    do {
        disturbed = false;
        setup_busy();
        check_busy(0, false, false, "a task that computes");
        check_busy(1u, true, false, "a task that yields");
        check_busy(2u, false, true, "a computing task that is killed");
        teardown_busy();
    } while (disturbed && ++tries < 5u);
    TEST_ASSERT_FALSE_MESSAGE(disturbed, "disturbed five times");
}

/* Real tasks and the idle loop's own count. A load of 60 % does not raise the
 * clocks. Once a full one has, a load of 50 % keeps them up, though it moves to
 * another CPU, and only one of a few percent lets them go. */
static void test_busy_two_thresholds(void)
{
#if defined(PLATFORM_X86_64)
    TEST_IGNORE_MESSAGE("x86-64 counts such a task as idle (IDLE_WAIT in sched.c)");
#endif
    if (cpu_count <= BUSY_CPU) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
    }
    setup_busy();
    cpu_boost_set_period_for_test(2u * BUSY_PERIOD_MS);
    start_busy_task(false);
    spin.work_ms = 24u;
    quiet_sleep_ms(6u * BUSY_PERIOD_MS);
    const uint32_t part_sets = jet_sets;
    spin.work_ms = 0;
    const bool rose = wait_rates(CPU_EMC_HIGH);
    spin.work_ms = 20u;
    if (cpu_count > BUSY_CPU + 1u) {
        (void)sched_set_task_affinity(spin.task, BUSY_CPU + 1u);
    }
    /* The hold and two windows, or more. */
    quiet_sleep_ms(BUSY_HOLD_MS + 5u * BUSY_PERIOD_MS);
    const bool stayed = rates_are(CPU_EMC_HIGH);
    const uint32_t sets = jet_sets;
    spin.work_ms = 1u;
    const bool fell = wait_rates(ALL_LOW);
    spin.run = false;
    TEST_ASSERT_TRUE_MESSAGE(part_sets == 0u, "60 % raised the clocks");
    TEST_ASSERT_TRUE(rose);
    TEST_ASSERT_TRUE_MESSAGE(stayed, "50 % on another CPU lowered them");
    TEST_ASSERT_EQUAL_UINT32(2u, sets);
    TEST_ASSERT_TRUE_MESSAGE(fell, "a few percent kept the clocks up");
    teardown_busy();
}

/* Work that a tick starts: 12 ms for each 10 ms at the low clocks, so it never
 * sleeps, and the same work in 5 ms at the high ones, over before the next tick.
 * No tick finds it running then, but its load is 50 %. */
static void test_busy_work_paced_by_the_tick(void)
{
#if defined(PLATFORM_X86_64)
    TEST_IGNORE_MESSAGE("x86-64 counts such a task as idle (IDLE_WAIT in sched.c)");
#endif
    if (cpu_count <= BUSY_CPU) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
    }
    setup_busy();
    cpu_boost_set_period_for_test(2u * BUSY_PERIOD_MS);
    start_busy_task(false);
    spin.per_tick_ms = 12u;
    const bool rose = wait_rates(CPU_EMC_HIGH);
    spin.per_tick_ms = 5u;
    quiet_sleep_ms(BUSY_HOLD_MS + 5u * BUSY_PERIOD_MS);
    const bool stayed = rates_are(CPU_EMC_HIGH);
    const uint32_t sets = jet_sets;
    const int32_t load = status().load[BUSY_CPU];
    spin.run = false;
    TEST_ASSERT_TRUE(rose);
    TEST_ASSERT_TRUE_MESSAGE(stayed, "5 ms per tick at the high clocks lowered them");
    TEST_ASSERT_EQUAL_UINT32(2u, sets);
    TEST_ASSERT_TRUE_MESSAGE(load >= 30 && load <= 80, "not about half");
    teardown_busy();
}

#if !defined(PLATFORM_X86_64)
/* A CPU with no task to run and 5 ms of interrupt handler at a time, each sent
 * from another CPU 50 us after the last one was done, so that the idle loop gets
 * to wait in between. */
#define LOAD_SGI    5u
static volatile bool sgi_run;
static volatile uint32_t sgi_done;

static void load_sgi_handler(void)
{
    timer_busy_wait_us(5000);
    sgi_done++;
}

static void load_sgi_enable(void *arg)
{
    (void)arg;
    gic_enable_irq(LOAD_SGI);       /* for this CPU */
    sgi_done = 0;
}

static void load_sgi_sender(void *arg)
{
    (void)arg;
    for (uint32_t sent = 0; sgi_run;) {
        if (sgi_done == sent) {
            timer_busy_wait_us(50);
            sent++;
            gic_send_sgi(LOAD_SGI, BUSY_CPU);
        }
    }
}

static void test_busy_interrupts_alone_are_load(void)
{
    if (cpu_count <= BUSY_CPU + 1u) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs");
    }
    setup_busy();
    cpu_boost_set_period_for_test(3u * BUSY_PERIOD_MS);
    TEST_ASSERT_EQUAL_INT(0, gic_register_handler(LOAD_SGI, load_sgi_handler));
    sgi_run = true;
    sgi_done = 1u;
    struct task *enable = task_create("sgi_on", load_sgi_enable, NULL);
    struct task *send = task_create("sgi_send", load_sgi_sender, NULL);
    if (enable != NULL && send != NULL) {
        task_set_affinity(enable, BUSY_CPU);
        scheduler_add_task(enable);
        for (uint32_t i = 0; i < 1000u && sgi_done != 0; i++) {
            quiet_sleep_ms(3);
        }
        task_set_affinity(send, BUSY_CPU + 1u);
        scheduler_add_task(send);
    }
    quiet_sleep_ms(9u * BUSY_PERIOD_MS);
    const uint32_t handled = sgi_done;
    const int32_t load = status().load[BUSY_CPU];
    sgi_run = false;
    const bool fell = wait_rates(ALL_LOW);
    (void)gic_unregister_handler(LOAD_SGI);
    TEST_ASSERT_TRUE(enable != NULL && send != NULL);
    uart_printf("  %u interrupts, load %d %%\n", handled, (int)load);
    TEST_ASSERT_TRUE_MESSAGE(handled > 20u, "the interrupts did not come");
    /* Near 100 %, less on a busy host; about 12 % if the handlers were idle time. */
    TEST_ASSERT_TRUE_MESSAGE(load >= 50, "interrupt handlers counted as idle");
    TEST_ASSERT_TRUE(fell);
    teardown_busy();
}
#endif

/* ---- The governor in simulated time ---- */

/* Its own looks and clock calls on the clocks above, half a second apart, and
 * one simulated CPU: the last slot of sched_diag[], which belongs to none. The
 * looks are a little late, as after a real sleep. */
#define SIM_CPU     (MAX_CPUS - 1u)
#define SIM_LOOK_MS (CPU_BOOST_PERIOD_MS + 1u)
static struct {
    uint64_t now;
    uint32_t looks;
    uint32_t changes;           /* of the CPU clock */
    uint32_t changed_at;        /* the look of the last one */
} sim;

static bool sim_is_high(void)
{
    return jet[CPUS].asked == CPU_BOOST_CPU_HIGH_HZ;
}

/* A look now, as when a holder wakes the governor. */
static void sim_step(void)
{
    const bool high = sim_is_high();
    cpu_boost_step_for_test(sim.now);
    if (sim_is_high() != high) {
        sim.changes++;
        sim.changed_at = sim.looks;
    }
}

static void sim_wake(void)
{
    sim.now += timer_get_frequency() / 1000u;
    sim_step();
}

/* The next look, after a window with a load of `load` per mille. */
static void sim_look(uint32_t load)
{
    const uint64_t window = timer_get_frequency() * SIM_LOOK_MS / 1000u;
    sched_diag[SIM_CPU].idle_time += window * (1000u - load) / 1000u;
    sched_diag[SIM_CPU].tick += 50u;
    sim.now += window;
    sim.looks++;
    sim_step();
}

/* A constant amount of work for `looks` looks: `work` per mille of what the CPU
 * can do at the low clocks, done at `speedup` per cent of that speed at the high
 * ones. The measured load is off by `error` per mille, in the direction that
 * would make the clocks change. */
static void sim_run(uint32_t looks, uint32_t work, uint32_t speedup, uint32_t error)
{
    while (looks-- > 0) {
        uint32_t load = sim_is_high() ? work * 100u / speedup : work;
        load = load > 1000u ? 1000u : load;
        if (sim_is_high()) {
            load = load > error ? load - error : 0u;
        } else {
            load = load + error < 1000u ? load + error : 1000u;
        }
        sim_look(load);
    }
}

/* With low clocks, or with the high ones of a prompt that has just ended. */
static void sim_start(bool high)
{
    if (cpu_count > SIM_CPU) {
        TEST_IGNORE_MESSAGE("every slot has a CPU");
    }
    set_busy_cfg(CPU_BOOST_PERIOD_MS, CPU_BOOST_JETSON_HOLD_MS);
    memset(&sim, 0, sizeof(sim));
    sim.now = timer_get_frequency() * 3600u;
    cpu_boost_simulate_for_test(&busy_cfg, SIM_CPU, sim.now);
    sim_step();                 /* the first look has nothing to compare */
    if (!high) {
        sim_run(2u, 0, 100u, 0);
        TEST_ASSERT_TRUE(rates_are(ALL_LOW));
    }
    sim.changes = 0;
}

static void sim_end(void)
{
    sched_diag[SIM_CPU].idle_time = 0;
    sched_diag[SIM_CPU].tick = 0;
    teardown_busy();
}

/* BPMP stops answering: only the CPU clock, which does not need it, moves. The
 * raises and then the restores of the others are counted and tried again after
 * longer and longer waits, and work once BPMP is back. */
static void test_busy_dead_bpmp(void)
{
    sim_start(false);
    for (uint32_t round = 0; round < 2u; round++) {
        jet[GPU].set_rc = jet[GPU].get_rc = -4;
        jet[EMC].set_rc = jet[EMC].get_rc = -4;
        const struct cpu_boost_status s0 = status();
        const uint32_t sets0 = jet[GPU].sets;
        const uint32_t token = round == 0 ? cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU) : 0u;
        /* The hold, then tries after 0, 0.5, 1.5, 3.5 and 7.5 s. */
        sim_run(round == 0 ? 20u : 22u, 0, 237u, 0);
        const struct cpu_boost_status s1 = status();
        const uint32_t failed = round == 0 ? s1.raise_failures - s0.raise_failures
                                           : s1.restore_failures - s0.restore_failures;
        TEST_ASSERT_TRUE_MESSAGE(jet[GPU].sets - sets0 == 5u, "back-off, GPU");
        TEST_ASSERT_TRUE_MESSAGE(failed == 10u, "back-off, both");
        TEST_ASSERT_EQUAL_UINT32(round == 0 ? CPU_BOOST_CPU_HIGH_HZ : CPU_BOOST_CPU_LOW_HZ,
                                 jet[CPUS].asked);
        jet[GPU].set_rc = jet[GPU].get_rc = 0;
        jet[EMC].set_rc = jet[EMC].get_rc = 0;
        sim_run(20u, 0, 237u, 0);
        TEST_ASSERT_TRUE_MESSAGE(rates_are(round == 0 ? ALL_HIGH : ALL_LOW),
                                 "not tried again");
        cpu_boost_end(token);
    }
    sim_end();
}

/* The EMC refuses while a CPU is busy, until the next try is seconds away. A
 * prompt that starts then does not wait for it. Inferences that follow each
 * other closely add one try in all, and the first after a pause one more. */
static void test_busy_failed_raise_and_a_prompt(void)
{
    for (uint32_t round = 0; round < 2u; round++) {
        sim_start(false);
        jet[EMC].set_rc = -1;
        /* Busy at the first look; tries after 0, 0.5, 1.5, 3.5 and 7.5 s. */
        sim_run(20u, 1000u, 237u, 0);
        TEST_ASSERT_EQUAL_UINT32(5u, status().raise_failures);
        if (round == 0) {
            jet[EMC].set_rc = 0;
            const uint32_t token = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
            sim_wake();
            TEST_ASSERT_TRUE_MESSAGE(rates_are(ALL_HIGH), "the prompt waited for the back-off");
            cpu_boost_end(token);
            continue;
        }
        for (uint32_t i = 0; i < 40u; i++) {
            const uint32_t token = cpu_boost_begin_for(CPU_BOOST_ONNX);
            sim_wake();
            cpu_boost_end(token);
            sim_wake();
            if (i == 19u) {
                TEST_ASSERT_TRUE_MESSAGE(status().raise_failures == 6u,
                                         "not one try for the first inferences");
                sim_run(3u, 1000u, 237u, 0);        /* longer than the hold */
            }
        }
        TEST_ASSERT_TRUE_MESSAGE(status().raise_failures == 7u, "not one try after the pause");
    }
    sim_end();
}

/* ---- Loading and launching a model ---- */

extern void rust_slm_test_hold_at(uint32_t point);
extern uint32_t rust_slm_test_held_at(void);
#define HOLD_LOAD       3u      /* kill_hold in runtime/src/lib.rs */
#define HOLD_CONFIGURE  5u

static size_t fixture_size;

static void load_entry(void *arg)
{
    (void)arg;
    job.rc = rust_slm_load((const uint8_t *)"load", fixture_buf, fixture_size);
    job.done = true;
    for (;;) {
        task_sleep_ms(1000);
    }
}

static void configure_entry(void *arg)
{
    (void)arg;
    job.rc = rust_slm_session_configure(job.session, SLM_GPU_CPU, 1u);
    job.done = true;
    for (;;) {
        task_sleep_ms(1000);
    }
}

/* Held in the middle, a load or a launch has the CPU and the EMC up and leaves
 * the GPU alone. They come down after it returns, though its task lives on,
 * and after a kill. */
static void check_load(void (*entry)(void *), uint32_t point, bool kill, const char *what)
{
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    load_prompt();
    TEST_ASSERT_EQUAL_INT(0, rust_slm_test_build_cli_fixture(
        fixture_buf, sizeof(fixture_buf), &fixture_size));
    setup_clocks(QUICK_PERIOD_MS, QUICK_HOLD_MS);
    rust_slm_test_hold_at(point);
    start_job(entry);
    const bool rose = wait_rates(CPU_EMC_HIGH);
    for (uint32_t i = 0; i < 1000u && rust_slm_test_held_at() != point; i++) {
        quiet_sleep_ms(3);
    }
    const bool held = rust_slm_test_held_at() == point;
    const struct cpu_boost_status s = status();
    if (kill) {
        TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(job.task, job.generation));
    }
    rust_slm_test_hold_at(0u);
    for (uint32_t i = 0; i < 1000u && !kill && !job.done; i++) {
        quiet_sleep_ms(3);
    }
    const bool done = job.done;
    const int32_t rc = job.rc;
    const bool fell = wait_rates(ALL_LOW);
    const uint32_t reaped = status().reaped;
    if (!kill) {
        (void)task_kill(job.task, job.generation);
    }
    TEST_ASSERT_TRUE_MESSAGE(rose && held, what);
    TEST_ASSERT_EQUAL_UINT32(1u, s.holders);
    TEST_ASSERT_EQUAL_UINT32(1u, s.loads);
    TEST_ASSERT_TRUE(s.wanted_high);
    TEST_ASSERT_TRUE_MESSAGE(fell, what);
    TEST_ASSERT_EQUAL_UINT32(kill ? 1u : 0u, reaped);
    TEST_ASSERT_TRUE_MESSAGE(done == !kill, what);
    TEST_ASSERT_TRUE_MESSAGE(kill || rc >= 0, what);
    TEST_ASSERT_EQUAL_UINT32(1u, jet[GPU].sets);        /* the lowering after boot */
    TEST_ASSERT_TRUE(test_wait_until("task reclaimed", job_task_is_gone, NULL,
                                     TEST_WAIT_S(3)) >= 0);
    if (kill && point == HOLD_CONFIGURE) {
        (void)rust_slm_test_abandon_prompt(job.session);
    }
    teardown_prompt();
    cpu_boost_set_period_for_test(TEST_PERIOD_MS);
}

static void test_busy_model_load_raises_cpu_and_emc(void)
{
    check_load(load_entry, HOLD_LOAD, false, "slm load");
    check_load(load_entry, HOLD_LOAD, true, "slm load, killed");
    check_load(configure_entry, HOLD_CONFIGURE, false, "slm launch");
    check_load(configure_entry, HOLD_CONFIGURE, true, "slm launch, killed");
}

/* A prompt while a CPU is busy: the GPU rises at once, with the next look a
 * minute away, and is the only one to come down when the prompt ends. */
static void test_busy_cpu_and_a_prompt(void)
{
    if (cpu_count <= BUSY_CPU) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
    }
    setup_busy();
    start_busy_task(false);
    const bool rose = wait_rates(CPU_EMC_HIGH);
    cpu_boost_set_period_for_test(60000u);
    quiet_sleep_ms(2u * BUSY_PERIOD_MS + 20u);
    const uint32_t token = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
    const bool all_rose = wait_rates(ALL_HIGH);
    const uint32_t gpu_sets = jet_sets;
    cpu_boost_set_period_for_test(BUSY_PERIOD_MS);
    task_sleep_wake(cpu_boost_governor_for_test());
    quiet_sleep_ms(2u * BUSY_PERIOD_MS);
    const uint64_t t0 = timer_get_count();
    cpu_boost_end(token);
    const bool gpu_fell = wait_rates(CPU_EMC_HIGH);
    const uint32_t hold = ms_between(t0, jet[GPU].set_at);
    quiet_sleep_ms(2u * BUSY_HOLD_MS);
    const bool stayed = rates_are(CPU_EMC_HIGH);
    const uint32_t sets = jet_sets;
    spin.run = false;
    TEST_ASSERT_TRUE(rose);
    TEST_ASSERT_TRUE(token != 0u);
    TEST_ASSERT_TRUE_MESSAGE(all_rose, "the GPU waited for the next look");
    TEST_ASSERT_EQUAL_UINT32(3u, gpu_sets);
    TEST_ASSERT_TRUE_MESSAGE(gpu_fell, "the GPU stayed up for a busy CPU");
    TEST_ASSERT_TRUE(hold >= BUSY_HOLD_MS);
    TEST_ASSERT_TRUE_MESSAGE(stayed, "CPU and EMC fell with the prompt");
    TEST_ASSERT_EQUAL_UINT32(4u, sets);
    TEST_ASSERT_TRUE(wait_rates(ALL_LOW));
    teardown_busy();
}

/* A prompt alone moves all three, the fastest first. */
static void test_busy_order_of_three_clocks(void)
{
    static const uint32_t order[6] = { CPUS, GPU, EMC, EMC, GPU, CPUS };
    setup_clocks(QUICK_PERIOD_MS, QUICK_HOLD_MS);
    const uint32_t token = cpu_boost_begin_for(CPU_BOOST_PROMPT_CPU);
    const bool rose = wait_rates(ALL_HIGH);
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(rose);
    TEST_ASSERT_TRUE(wait_rates(ALL_LOW));
    TEST_ASSERT_EQUAL_UINT32(6u, jet_sets);
    for (uint32_t i = 0; i < 6u; i++) {
        TEST_ASSERT_EQUAL_UINT32(order[i], jet_order[i]);
    }
    teardown_busy();
}

#if defined(ENABLE_NETWORKING)
extern void net_test_set_pump_task(struct task *t);

static void telnet_reader_entry(void *arg)
{
    struct shell_io *io = arg;
    char c;
    task_input_wait_end(0);
    job.rc = io->read_buf(io, &c, 1);
    job.done = true;
}

static struct task *start_pinned(const char *name, void (*entry)(void *), void *arg)
{
    struct task *t = task_create(name, entry, arg);
    if (t != NULL) {
        task_set_affinity(t, BUSY_CPU);
        scheduler_add_task(t);
    }
    return t;
}
#endif

/* Nothing to do: net_pump polls a quiet network, a telnet session is open with
 * nobody typing, and the governor looks. No CPU is busy at any look, and no
 * clock is set or even read. Not on CPU 0, where a board has net_pump:
 * quiet_sleep_ms() would hide it there. */
static void test_busy_quiet_network_is_not_busy(void)
{
#if defined(ENABLE_NETWORKING)
    if (cpu_count <= BUSY_CPU) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
    }
    setup_busy();
    struct shell_io *io = shell_io_tcp_test_open(39u);
    TEST_ASSERT_NOT_NULL(io);
    struct task *reader = start_pinned("telnet", telnet_reader_entry, io);
    struct task *pump = start_pinned("net_pump", net_pump_task_entry, NULL);
    TEST_ASSERT_TRUE(reader != NULL && pump != NULL);
    const uint32_t reader_gen = reader->generation, pump_gen = pump->generation;
    uint64_t yields = 0, sleeps0 = 0, sleeps = 0;
    net_pump_get_counts(&yields, &sleeps0);
    const uint32_t gets = jet[GPU].gets + jet[EMC].gets + jet[CPUS].gets;
    uint32_t busy = 0;
    for (uint32_t i = 0; i < 25u; i++) {        /* six windows */
        quiet_sleep_ms(10);
        busy |= status().busy_cpus;
    }
    const bool waiting = !job.done;
    net_pump_get_counts(&yields, &sleeps);
    (void)task_kill(pump, pump_gen);
    net_test_set_pump_task(NULL);
    lwip_core_check_arm(false);
    shell_io_tcp_test_close(io);
    for (uint32_t i = 0; i < 300u && !job.done; i++) {
        quiet_sleep_ms(3);
    }
    if (!job.done) {
        (void)task_kill(reader, reader_gen);
    }
    shell_io_tcp_test_free(io);
    TEST_ASSERT_TRUE(waiting);
    TEST_ASSERT_TRUE_MESSAGE(sleeps > sleeps0 + 5u, "net_pump did not run");
    TEST_ASSERT_EQUAL_HEX32(0u, busy);
    TEST_ASSERT_EQUAL_UINT32(0u, jet_sets);
    TEST_ASSERT_EQUAL_UINT32(gets, jet[GPU].gets + jet[EMC].gets + jet[CPUS].gets);
    teardown_busy();
#else
    TEST_IGNORE_MESSAGE("no network in this kernel");
#endif
}

/* The decision for one CPU, on counts this test writes: the last slot of
 * sched_diag[] belongs to no CPU. */
static void test_busy_window(void)
{
    const uint32_t c = MAX_CPUS - 1u;
    if (cpu_count > c) {
        TEST_IGNORE_MESSAGE("every slot has a CPU");
    }
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    cpu_boost_set_period_for_test(TEST_PERIOD_MS);
    const uint64_t window = timer_get_frequency() * TEST_PERIOD_MS / 1000u;
    volatile uint64_t *idle = &sched_diag[c].idle_time;
    volatile uint32_t *tick = &sched_diag[c].tick;
    uint64_t now = 1000u;
    *idle = 7u;
    *tick = UINT32_MAX - 1u;

    TEST_ASSERT_FALSE(cpu_boost_watch_for_test(c, now, false)); /* nothing to compare */
    *tick += 3u;                                                /* wraps */
    TEST_ASSERT_FALSE_MESSAGE(cpu_boost_watch_for_test(c, now + window - 1u, false),
                              "busy before the window is over");
    TEST_ASSERT_TRUE_MESSAGE(cpu_boost_watch_for_test(c, now += window, false),
                             "a tick count that wraps");
    /* An early look: as before. */
    *idle += window;
    TEST_ASSERT_TRUE(cpu_boost_watch_for_test(c, now + 1u, false));
    *tick += 5u;
    TEST_ASSERT_FALSE(cpu_boost_watch_for_test(c, now += window, false));

    TEST_ASSERT_FALSE_MESSAGE(cpu_boost_watch_for_test(c, now += window, false), "no ticks");
    *tick += 1u;
    TEST_ASSERT_FALSE_MESSAGE(cpu_boost_watch_for_test(c, now += window, false), "one tick");
    *tick += 2u;
    TEST_ASSERT_TRUE(cpu_boost_watch_for_test(c, now += window, false));

    /* A late look covers all the time since the last one: 80 % here. */
    *tick += 1000u;
    *idle += 2u * window;
    TEST_ASSERT_FALSE(cpu_boost_watch_for_test(c, now += 10u * window, false));
    *tick += 1000u;
    *idle += 2u * window;
    TEST_ASSERT_TRUE(cpu_boost_watch_for_test(c, now += 10u * window, true));

    /* A wait longer than the window, counted at its end. */
    *tick += 5u;
    *idle += 3u * window;
    TEST_ASSERT_FALSE_MESSAGE(cpu_boost_watch_for_test(c, now += window, true), "a long wait");
    *idle = 0;
    *tick = 0;
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
}

/* 8 s of it: a cycle takes 1.5 to 2 s. Returns how often the clocks changed. */
static uint32_t run_constant_work(uint32_t work, uint32_t speedup, uint32_t error, bool *high)
{
    sim_start(*high);
    sim_run(16u, work, speedup, error);
    *high = sim_is_high();
    return sim.changes;
}

/* Work that memory makes 15 times faster at the high clocks fills a CPU at the
 * low ones and is 6 % at the high ones: no threshold keeps the clocks where they
 * are. Without the growing hold they change 400 times in 5 minutes. */
static void test_busy_hold_grows_when_the_clocks_cycle(void)
{
    uint32_t worst = 0, longest = 0;
    for (uint32_t work = 900u; work <= 2900u; work += 500u) {
        sim_start(false);
        sim_run(600u, work, 1500u, 20u);
        worst = sim.changes > worst ? sim.changes : worst;
        const uint32_t hold_ms = status().busy_hold_ms;
        longest = hold_ms > longest ? hold_ms : longest;
    }

    /* The same for a load just past the two thresholds. */
    sim_start(false);
    sim_run(600u, 900u, 450u, 20u);
    const uint32_t margin = sim.changes;

    /* A burst of 3 s and quiet: up for the burst, down 1 s after it. Again 20 s
     * later. Then two bursts 5 s apart: the second hold is 2 s. */
    sim_start(false);
    uint32_t down_after[4];
    static const uint32_t pause[4] = { 40u, 40u, 10u, 60u };
    for (uint32_t i = 0; i < 4u; i++) {
        sim_run(6u, 1000u, 237u, 0u);
        const uint32_t end = sim.looks;
        sim_run(pause[i], 0u, 237u, 0u);
        down_after[i] = sim.changed_at - end;
    }
    sim_end();
    uart_printf("  clock changes in 5 min: %u, %u; down after %u %u %u %u looks\n", worst,
                margin, down_after[0], down_after[1], down_after[2], down_after[3]);
    TEST_ASSERT_TRUE_MESSAGE(worst > 2u && worst <= 30u, "cycling is not slowed down");
    TEST_ASSERT_TRUE_MESSAGE(margin <= 30u, "cycling is not slowed down");
    TEST_ASSERT_EQUAL_UINT32(60u * CPU_BOOST_PERIOD_MS, longest);
    TEST_ASSERT_EQUAL_UINT32(2u, down_after[0]);
    TEST_ASSERT_EQUAL_UINT32(2u, down_after[1]);
    TEST_ASSERT_EQUAL_UINT32(2u, down_after[2]);
    TEST_ASSERT_EQUAL_UINT32(4u, down_after[3]);
}

/* A prompt that fills a CPU is no busy period: the hold after it does not grow,
 * however close the prompts are. */
static void test_busy_hold_does_not_grow_with_prompts(void)
{
    sim_start(false);
    for (uint32_t i = 0; i < 4u; i++) {
        const uint32_t token = cpu_boost_begin_for(CPU_BOOST_PROMPT_CPU);
        sim_wake();
        TEST_ASSERT_TRUE(rates_are(ALL_HIGH));
        sim_run(4u, 1000u, 100u, 0);
        cpu_boost_end(token);
        sim_run(4u, 0, 100u, 0);
        TEST_ASSERT_TRUE(rates_are(ALL_LOW));
        TEST_ASSERT_EQUAL_UINT32(CPU_BOOST_JETSON_HOLD_MS, status().busy_hold_ms);
    }

    /* A busy CPU raises the clocks, but a prompt that outlasts it by more than
     * the hold lowers them. The next busy CPU does not come after a cycle. */
    sim_start(false);
    sim_run(2u, 1000u, 100u, 0);
    TEST_ASSERT_TRUE(rates_are(CPU_EMC_HIGH));
    const uint32_t token = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
    sim_run(4u, 0, 100u, 0);
    cpu_boost_end(token);
    sim_run(4u, 0, 100u, 0);
    TEST_ASSERT_TRUE(rates_are(ALL_LOW));
    sim_run(2u, 1000u, 100u, 0);
    TEST_ASSERT_TRUE(rates_are(CPU_EMC_HIGH));
    TEST_ASSERT_EQUAL_UINT32(CPU_BOOST_JETSON_HOLD_MS, status().busy_hold_ms);
    sim_end();
}

/* 30 % at the high clocks, and single windows of 5 %: the clocks stay. Three
 * such windows lower them, and then 30 % does not raise them. */
static void test_busy_load_that_dips_keeps_the_clocks(void)
{
    sim_start(false);
    sim_look(1000u);
    TEST_ASSERT_TRUE(rates_are(CPU_EMC_HIGH));
    for (uint32_t i = 0; i < 4u; i++) {
        sim_run(3u, 300u, 100u, 0);
        sim_look(50u);
    }
    sim_run(4u, 300u, 100u, 0);
    TEST_ASSERT_TRUE_MESSAGE(rates_are(CPU_EMC_HIGH) && sim.changes == 1u,
                             "one quiet window lowered the clocks");
    sim_run(3u, 50u, 100u, 0);
    sim_run(4u, 300u, 100u, 0);
    TEST_ASSERT_TRUE_MESSAGE(rates_are(ALL_LOW), "30 % raised the clocks");
    sim_end();
}

/* However exactly the lowering falls on the end of the hold, a CPU that is busy
 * at the next look raises the clocks again. */
static void test_busy_again_right_after_the_lowering(void)
{
    const uint64_t half = timer_get_frequency() * CPU_BOOST_JETSON_HOLD_MS / 2000u;
    for (uint32_t late = 0; late < 40u; late++) {
        sim_start(false);
        sim_look(1000u);
        const uint64_t busy_at = sim.now;
        TEST_ASSERT_TRUE(rates_are(CPU_EMC_HIGH));
        sim.now = busy_at + half;
        sched_diag[SIM_CPU].idle_time += half;
        sched_diag[SIM_CPU].tick += 50u;
        sim_step();
        sim.now = busy_at + 2u * half - 20u + late;
        sched_diag[SIM_CPU].idle_time += half;
        sched_diag[SIM_CPU].tick += 50u;
        sim_step();
        TEST_ASSERT_TRUE(sim_is_high() == (late < 20u));
        sim_look(1000u);
        sim_look(1000u);
        TEST_ASSERT_TRUE_MESSAGE(rates_are(CPU_EMC_HIGH), "the clocks stayed low");
    }
    sim_end();
}

/* No constant amount of work makes the clocks go up and down, however much of
 * the memory's or the CPU's higher clock it can use. */
static void test_busy_constant_work_settles(void)
{
    static const uint32_t speedups[] = { 100u, 214u, 237u, 300u, 350u, 400u, 450u };
    uint32_t bad_work = 0, bad_speedup = 0;
    for (uint32_t s = 0; s < sizeof(speedups) / sizeof(speedups[0]); s++) {
        for (uint32_t work = 0; work <= 1500u; work += 10u) {
            for (uint32_t start = 0; start < 2u; start++) {
                /* Clocks that a prompt left high may fall once before the
                 * work raises them. */
                bool high = start != 0;
                /* At 4.5 there is no room for the error of a tick. */
                const uint32_t error = speedups[s] <= 400u ? 20u : 0u;
                if (run_constant_work(work, speedups[s], error, &high) > 1u + start) {
                    bad_work = work;
                    bad_speedup = speedups[s];
                }
            }
        }
    }
    if (bad_speedup != 0) {
        uart_printf("  up and down for ever: work %u/1000, %u %% as fast at the high clocks\n",
                    bad_work, bad_speedup);
    }

    /* Where some loads end up: work in per mille of a CPU at the low clocks. */
    bool idle = false, part = false, full = false, network = true;
    (void)run_constant_work(50u, 237u, 20u, &idle);
    (void)run_constant_work(600u, 237u, 20u, &part);
    (void)run_constant_work(1000u, 237u, 20u, &full);
    (void)run_constant_work(1040u, 306u, 20u, &network);    /* 420 Mbit/s: 34 % there */
    /* A CPU that was busy and then has less to do. */
    sim_start(false);
    sim_run(10u, 1000u, 237u, 0u);
    const bool busy = sim_is_high();
    sim_run(10u, 450u, 237u, 0u);
    const bool light = sim_is_high();
    sim_end();
    TEST_ASSERT_TRUE_MESSAGE(bad_speedup == 0, "constant work moves the clocks for ever");
    TEST_ASSERT_FALSE_MESSAGE(idle, "5 % raised the clocks");
    TEST_ASSERT_FALSE_MESSAGE(part, "60 % at the low clocks raised them");
    TEST_ASSERT_TRUE_MESSAGE(full, "a full CPU did not raise them");
    TEST_ASSERT_TRUE_MESSAGE(busy, "a full CPU did not raise them");
    TEST_ASSERT_FALSE_MESSAGE(light, "19 % kept them up");
    TEST_ASSERT_TRUE_MESSAGE(network, "34 % did not keep them up");
}

/* Fixed mode and `cpu ndiv` include the CPU clock. */
static void test_busy_cpu_clock_modes(void)
{
    setup_clocks(QUICK_PERIOD_MS, QUICK_HOLD_MS);
    TEST_ASSERT_EQUAL_INT(0, run_clocks("fixed", NULL));
    TEST_ASSERT_TRUE(rates_are(ALL_HIGH));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "`clocks fixed` was given"));

    TEST_ASSERT_EQUAL_INT(0, run_clocks("ndiv", "105"));
    TEST_ASSERT_EQUAL_UINT32(1344000000u, jet[CPUS].asked);
    TEST_ASSERT_EQUAL_INT(CPU_BOOST_MANUAL, status().mode);
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("ndiv", "8"));
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("ndiv", "136"));
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("ndiv", "-1"));
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("ndiv", NULL));
    TEST_ASSERT_EQUAL_UINT32(1344000000u, jet[CPUS].asked);
    TEST_ASSERT_EQUAL_INT(0, run_clocks(NULL, NULL));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "a rate was set by hand"));

    TEST_ASSERT_EQUAL_INT(0, run_clocks("auto", NULL));
    TEST_ASSERT_TRUE(wait_rates(ALL_LOW));
    jet[CPUS].ignores = true;
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("fixed", NULL));
    jet[CPUS].ignores = false;
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
#if !defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_INT(-1, run_clocks("ndiv", "105"));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "not running"));
#endif
    teardown_busy();
}

/* `clocks` while CPU 2 is busy; returns the load it printed for that CPU, 0 for
 * none. Looks again while that is under 90 %: the CPU's last idle wait counts in
 * the window it ends in, which can then show less and still be busy, and a CPU
 * that took fewer than two ticks in a window, as on a loaded host, is not
 * measured (`-`). */
static uint32_t run_clocks_busy(const uint32_t rates[3])
{
    uint32_t load2 = 0;
    for (uint32_t i = 0; i < 100u && load2 < 90u && wait_rates(rates); i++) {
        quiet_sleep_ms(20);
        (void)run_clocks(NULL, NULL);
        /* The third number; the first is CPU 0, this test's own. */
        const char *load_line = strstr(clocks_out, "  cpu load   ");
        uint32_t spaces = 0;
        load2 = 0;
        for (const char *p = load_line; p != NULL && *p != '\0' && *p != '%'; p++) {
            spaces += *p == ' ' ? 1u : 0u;      /* it follows the 8th */
            if (spaces == 8u && *p >= '0' && *p <= '9') {
                load2 = load2 * 10u + (uint32_t)(*p - '0');
            }
        }
    }
    return load2;
}

/* `clocks` says what keeps the clocks up. On a loaded host an idle virtual CPU
 * has a load too, 20 to 36 % seen, and is then named as well (#1773). So the
 * governor looks at one CPU only: first at one that does not exist and is never
 * busy, then at the busy one. test_busy_cpu_raises_cpu_and_emc() has it look at
 * every CPU. */
static void test_busy_clocks_command_says_why(void)
{
    if (cpu_count <= BUSY_CPU || cpu_count > SIM_CPU) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs and a free slot");
    }
    setup_clocks_on(BUSY_PERIOD_MS, BUSY_HOLD_MS, SIM_CPU);
    TEST_ASSERT_EQUAL_INT(0, run_clocks(NULL, NULL));
    TEST_ASSERT_NOT_NULL(strstr(clocks_out, "no inference, no model load and no busy CPU"));

    const uint32_t load = cpu_boost_begin_for(CPU_BOOST_LOAD);
    const bool load_rose = wait_rates(CPU_EMC_HIGH);
    quiet_sleep_ms(20);
    (void)run_clocks(NULL, NULL);
    const bool named = strstr(clocks_out, "because    1 model load(s) or launch(es) running "
                                          "(CPU and EMC only)\r\n") != NULL;
    cpu_boost_end(load);
    TEST_ASSERT_TRUE(load_rose);
    TEST_ASSERT_TRUE_MESSAGE(named, "model load not named");
    TEST_ASSERT_TRUE(wait_rates(ALL_LOW));

    /* A window in which this test's own work is under 20 %. */
    const uint32_t window_ms = 3u * BUSY_PERIOD_MS;
    setup_clocks_on(window_ms, BUSY_HOLD_MS, BUSY_CPU);
    start_busy_task(false);
    bool rose = false;
    for (uint32_t i = 0; i < 10u && !rose; i++) {   /* until CPU 2 gets host time */
        rose = wait_rates(CPU_EMC_HIGH);
    }
    const uint32_t load2 = run_clocks_busy(CPU_EMC_HIGH);
    if (load2 < 90u || load2 > 100u) {
        uart_printf("  load of CPU 2 read as %u from:\n", load2);
        uart_puts(clocks_out);
    }
    const bool busy = strstr(clocks_out, "busy CPU: 2 (CPU and EMC only)") != NULL &&
                      strstr(clocks_out, "governor   clocks high;") != NULL;
    const uint32_t token = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
    const bool all_rose = wait_rates(ALL_HIGH);
    quiet_sleep_ms(2u * window_ms);
    (void)run_clocks_busy(ALL_HIGH);
    const bool both = strstr(clocks_out, "1 inference(s) running; busy CPU: 2\r\n") != NULL;
    if (!both) {
        uart_puts(clocks_out);
    }
    spin.run = false;
    quiet_sleep_ms(3u * window_ms);
    cpu_boost_end(token);
    /* A loaded host can let the hold pass before the command looks, or give the
     * idle CPU 2 a load. Then once more, after another inference. */
    bool held = false;
    for (uint32_t i = 0; i < 20u && !held; i++) {
        if (i != 0) {
            const uint32_t again = cpu_boost_begin_for(CPU_BOOST_PROMPT_GPU);
            (void)wait_rates(ALL_HIGH);
            quiet_sleep_ms(window_ms);
            cpu_boost_end(again);
        }
        (void)run_clocks(NULL, NULL);
        held = strstr(clocks_out, "hold after an inference, a model load or a busy "
                                  "CPU") != NULL;
    }
    TEST_ASSERT_TRUE(rose && all_rose);
    TEST_ASSERT_TRUE_MESSAGE(load2 >= 90u && load2 <= 100u, "load of CPU 2 not printed");
    TEST_ASSERT_TRUE_MESSAGE(busy, "busy CPU not named");
    TEST_ASSERT_TRUE_MESSAGE(both, "inference and busy CPU not named");
    TEST_ASSERT_TRUE_MESSAGE(held, "hold not named");
    TEST_ASSERT_TRUE(wait_rates(ALL_LOW));
    teardown_busy();
}

int test_suite_cpu_boost(void)
{
    UnityBegin("CPU clock boost tests (#1544)");
    cpu_boost_set_period_for_test(TEST_PERIOD_MS);

    RUN_TEST(test_boost_ends_with_the_last_token);
    RUN_TEST(test_boost_ends_when_the_prompt_fails);
    RUN_TEST(test_boost_not_begun_for_a_stale_model);
    RUN_TEST(test_boost_ends_when_the_callback_aborts);
    RUN_TEST(test_boost_ends_on_slm_stop);
    RUN_TEST(test_boost_ends_on_ctrl_c);
    RUN_TEST(test_boost_ends_when_the_connection_closes);
    RUN_TEST(test_boost_reboot_does_not_wait_for_the_prompt);
    RUN_TEST(test_boost_ends_when_a_running_prompt_is_killed);
    RUN_TEST(test_boost_ends_when_a_sleeping_prompt_is_killed);
    RUN_TEST(test_boost_ends_on_shell_kill);
    RUN_TEST(test_boost_ends_on_lua_task_kill);
    RUN_TEST(test_boost_ends_on_scheduler_terminate_task);
    RUN_TEST(test_boost_prompt_killed_before_the_raise);
    RUN_TEST(test_boost_prompt_killed_during_the_raise);
    RUN_TEST(test_boost_lasts_until_the_last_holder_ends);
    RUN_TEST(test_boost_killed_holder_leaves_the_other_its_clock);
    RUN_TEST(test_boost_refused_second_prompt_changes_nothing);
    RUN_TEST(test_boost_begin_during_the_restore);
    RUN_TEST(test_boost_reused_task_slot_is_not_the_holder);
    RUN_TEST(test_boost_task_lost_with_its_cpu);
    RUN_TEST(test_boost_terminated_task_not_reclaimed);
    RUN_TEST(test_boost_does_not_wait_for_the_next_look);
    RUN_TEST(test_boost_stale_token_is_ignored);
    RUN_TEST(test_boost_full_table_refuses);
    RUN_TEST(test_boost_failed_raise_does_not_stop_the_prompt);
    RUN_TEST(test_boost_raise_that_reports_failure_is_restored);
    RUN_TEST(test_boost_unreadable_clock_is_left_alone);
    RUN_TEST(test_boost_clock_below_the_request_is_accepted);
    RUN_TEST(test_boost_failed_restore_is_retried);
    RUN_TEST(test_boost_failed_restore_backs_off);
    RUN_TEST(test_boost_throttling_is_reported_once_per_raise);
    RUN_TEST(test_boost_past_throttling_is_not_reported);
    RUN_TEST(test_boost_throttling_in_a_short_prompt);
    RUN_TEST(test_boost_unreadable_throttling_is_read_once);
    RUN_TEST(test_boost_target_follows_the_firmware_maximum);
    RUN_TEST(test_boost_fast_clock_is_left_alone);
    RUN_TEST(test_boost_governor_stays_on_cpu_0);
    RUN_TEST(test_boost_survives_a_killed_governor);
    RUN_TEST(test_boost_governor_killed_during_a_clock_call);
    RUN_TEST(test_boost_makes_no_call_per_token);
    RUN_TEST(test_boost_without_a_backend);
    RUN_TEST(test_boost_other_uses_are_refused);

    RUN_TEST(test_jet_lowers_after_boot);
    RUN_TEST(test_jet_raises_gpu_first_and_lowers_it_last);
    RUN_TEST(test_jet_lowers_after_every_prompt_exit);
    RUN_TEST(test_jet_back_to_back_prompts_keep_the_clocks);
    RUN_TEST(test_jet_one_clock_fails_to_rise);
    RUN_TEST(test_jet_failing_raise_is_not_tried_per_inference);
    RUN_TEST(test_jet_failed_restore_is_retried);
    RUN_TEST(test_jet_refused_floor_is_retried);
    RUN_TEST(test_jet_clock_above_its_floor_is_lowered);
    RUN_TEST(test_jet_fixed_mode_ignores_holders);
    RUN_TEST(test_jet_fixed_mode_left_during_a_prompt);
    RUN_TEST(test_jet_fixed_mode_that_fails);
    RUN_TEST(test_jet_manual_mode_changes_nothing);
    RUN_TEST(test_jet_killed_governor_is_replaced);
    RUN_TEST(test_jet_keepalive_waits_for_the_first_governor);
    RUN_TEST(test_jet_failed_respawn_is_tried_again);
    RUN_TEST(test_jet_respawn_waits_for_its_cpu);
    RUN_TEST(test_jet_does_not_wait_for_the_next_look);
    RUN_TEST(test_jet_onnx_inference_is_a_holder);
    RUN_TEST(test_jet_gpu_checks_are_holders);
    RUN_TEST(test_jet_stats_use_the_rate_reached);
    RUN_TEST(test_jet_clocks_command);

    RUN_TEST(test_busy_window);
    RUN_TEST(test_busy_constant_work_settles);
    RUN_TEST(test_busy_hold_grows_when_the_clocks_cycle);
    RUN_TEST(test_busy_hold_does_not_grow_with_prompts);
    RUN_TEST(test_busy_load_that_dips_keeps_the_clocks);
    RUN_TEST(test_busy_again_right_after_the_lowering);
    RUN_TEST(test_busy_order_of_three_clocks);
    RUN_TEST(test_busy_cpu_raises_cpu_and_emc);
    RUN_TEST(test_busy_two_thresholds);
    RUN_TEST(test_busy_work_paced_by_the_tick);
#if !defined(PLATFORM_X86_64)
    RUN_TEST(test_busy_interrupts_alone_are_load);
#endif
    RUN_TEST(test_busy_dead_bpmp);
    RUN_TEST(test_busy_failed_raise_and_a_prompt);
    RUN_TEST(test_busy_model_load_raises_cpu_and_emc);
    RUN_TEST(test_busy_cpu_and_a_prompt);
    RUN_TEST(test_busy_quiet_network_is_not_busy);
    RUN_TEST(test_busy_cpu_clock_modes);
    RUN_TEST(test_busy_clocks_command_says_why);

    /* A failed assert leaves its test early. */
    spin.run = false;
    jet[CPUS].ignores = false;
    jet[GPU].hold_set = false;
    jet[EMC].hold_set = false;
    clk.hold_get = false;
    clk.hold_set = false;
    clk.hold_applied = false;
    (void)cpu_boost_reset_for_test();
    cpu_boost_set_period_for_test(CPU_BOOST_PERIOD_MS);
    return (int)UnityEnd();
}

#endif /* ENABLE_BOOT_TESTS */
