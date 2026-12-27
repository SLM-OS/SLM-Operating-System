/*
 * test_sshd.c — sshd public-API + RX ring regression coverage (#199a).
 *
 * Targets:
 *
 *   - sshd_get_stats fills a sane initial state when the daemon has
 *     never been started in this test run.
 *   - sshd_get_stats tolerates NULL out without crashing.
 *   - Ring push/pop round-trip for sub-capacity, exact-capacity, and
 *     over-capacity writes — would have caught the data-loss path
 *     where the lwIP callback freed a pbuf after only partially
 *     pushing it into the ring.
 *   - Ring wrap-around: head/tail wrap independently.
 *   - Slot allocation respects the SSHD_MAX_SESSIONS pool cap.
 *
 * Out of scope: end-to-end KEX over a real TCP connection. Those
 * paths are validated by the hardware bring-up checklist (see
 * docs/security.md).
 */

#include "sshd.h"
#include "sshd_test.h"
#include "littlefs_slm.h"
#include "lfs.h"
#include "net.h"
#include "passwd.h"
#include "sched.h"
#include "shell.h"
#include "shell_internal.h"
#include "shell_io.h"
#include "shell_session.h"
#include "slm_ffi.h"
#include "task.h"
#include "timer.h"
#include "uart.h"
#include "unity.h"
#include "vfs.h"

#include <stdint.h>
#include <string.h>

static void test_initial_stats_are_stopped(void)
{
    struct sshd_stats st;
    /* Pre-seed to catch a sshd_get_stats that no-ops or partially fills. */
    memset(&st, 0xCC, sizeof(st));
    sshd_get_stats(&st);
    TEST_ASSERT_FALSE(st.running);
    TEST_ASSERT_EQUAL_UINT16(0, st.port);
    /* Counters are best-effort but never decrement once a session
     * has been seen. In a fresh test run they're zero; if the daemon
     * was started in an earlier test, they're whatever value those
     * sessions left behind. We assert "structurally sane" only. */
    TEST_ASSERT_TRUE(st.kex_failed <= st.connections_accepted);
}

static void test_get_stats_tolerates_null(void)
{
    /* No assertions — the requirement is "doesn't crash". A failing
     * NULL dereference would fault here and the test harness would
     * surface a panic. */
    sshd_get_stats(NULL);
    TEST_PASS();
}

static void test_ring_push_pop_roundtrip(void)
{
    sshd_test_release_all_slots();
    void *c = sshd_test_take_slot();
    TEST_ASSERT_NOT_NULL(c);

    uint8_t in[64];
    for (size_t i = 0; i < sizeof(in); i++) {
        in[i] = (uint8_t)(i * 17u + 3u);
    }

    size_t pushed = sshd_test_ring_push(c, in, sizeof(in));
    TEST_ASSERT_EQUAL_UINT(sizeof(in), pushed);

    uint8_t out[64];
    memset(out, 0, sizeof(out));
    size_t popped = sshd_test_ring_pop(c, out, sizeof(out));
    TEST_ASSERT_EQUAL_UINT(sizeof(in), popped);
    TEST_ASSERT_EQUAL_MEMORY(in, out, sizeof(in));

    sshd_test_release_slot(c);
}

/* #1695: the session must count as closed as soon as the peer is gone, with
 * no read or write in between: a Lua script may do neither, and bytes the
 * peer sent before can still be unread. */
static void test_session_io_closed_when_peer_gone(void)
{
    for (int reset = 0; reset < 2; reset++) {
        sshd_test_release_all_slots();
        void *c = sshd_test_take_slot();
        TEST_ASSERT_NOT_NULL(c);
        struct shell_io *io = sshd_test_io_create(c);
        TEST_ASSERT_NOT_NULL(io);
        const bool before = io->is_open(io);
        const size_t sent = sshd_test_ring_push(c, "x", 1);
        sshd_test_peer_gone(c, reset != 0);
        const bool after = io->is_open(io);
        sshd_test_io_destroy(io);
        sshd_test_release_slot(c);
        TEST_ASSERT_TRUE(before);
        TEST_ASSERT_EQUAL_UINT(1, sent);
        TEST_ASSERT_FALSE_MESSAGE(after, reset ? "open after a reset (#1695)"
                                               : "open after a FIN (#1695)");
    }
}

/* A session's writer in its own task, so that one that never returns fails
 * the test instead of hanging it. */
#define SW_LEN 2048u            /* two chunks of io_write() */

static struct {
    void            *slot;
    struct shell_io *io;
    volatile bool    done;
    bool             lock;      /* write with the shell command lock held */
    bool             read;      /* wait for input, as at the prompt */
    const char      *command;   /* run this in a shell session instead */
    int              command_rc; /* what that command returned */
    volatile bool    stay;      /* the task lives on after `done` */
    volatile bool    writing;
    volatile bool    other_done;
    uint64_t         other_at;
} sw;

static void sw_run_command(void)
{
    struct shell_session *s = shell_session_alloc();
    if (s == NULL) {
        return;
    }
    s->io = sw.io;
    shell_session_bind(task_current(), s);
    sw.command_rc = shell_execute(sw.command);
    shell_session_unbind(task_current());
    s->io = NULL;
    shell_session_free(s);
}

static void sw_task(void *arg)
{
    (void)arg;
    static const char text[SW_LEN];
    const bool locked = sw.lock && shell_mutation_lock();
    sw.writing = true;
    if (sw.command != NULL) {
        sw_run_command();
    } else if (sw.read) {
        (void)sw.io->read_char(sw.io);
    } else {
        sw.io->write(sw.io, text, sizeof(text));
    }
    shell_mutation_unlock(locked);
    sw.done = true;
    while (sw.stay) {
        sleep_ms(10);
    }
    task_exit();
}

static bool sw_done_within(uint32_t ms)
{
    for (uint32_t t = 0; t < ms && !sw.done; t += 10u) {
        sleep_ms(10);
    }
    return sw.done;
}

static bool sw_start(uint32_t window, bool connected, bool keying)
{
    sshd_test_release_all_slots();
    sw.done = false;
    sw.writing = false;
    sw.slot = sshd_test_take_slot();
    sw.io = (sw.slot == NULL) ? NULL :
            sshd_test_session_open(sw.slot, window, connected);
    if (sw.io == NULL) {
        return false;
    }
    sshd_test_session_keying(sw.slot, keying);
    struct task *t = task_create_with_priority("ssh_writer", sw_task, NULL,
                                               TASK_PRIORITY_IDLE);
    if (t == NULL) {
        sshd_test_session_close(sw.slot, sw.io);
        sw.io = NULL;
        return false;
    }
    task_set_affinity(t, 0);    /* as a session task */
    scheduler_add_task(t);
    return true;
}

/* Ends a writer that is still waiting, then frees the session; when the
 * writer can't be ended, leaves the session to it. */
static void sw_finish(void)
{
    sw.io->close(sw.io);
    if (sw_done_within(2000u)) {
        sshd_test_session_close(sw.slot, sw.io);
        sshd_test_release_slot(sw.slot);
    }
}

/* #1695: with the connection gone a send fails, but the last wolfSSH error is
 * still the "nothing to read" of the last read. The writer took that for a
 * full send buffer and tried again for ever. */
static void test_session_write_ends_when_send_fails(void)
{
    TEST_ASSERT_TRUE(sw_start(1u << 20, false, false));
    const bool ended = sw_done_within(2000u);
    const bool open = sw.io->is_open(sw.io);
    sw_finish();
    TEST_ASSERT_TRUE_MESSAGE(ended, "still writing to a lost connection (#1695)");
    TEST_ASSERT_FALSE(open);
}

/* What a writer can wait for, and what ends each wait. */
static const struct {
    const char *name;
    uint32_t    window;
    bool        keying;
} sw_waits[] = {
    { "send buffer full",    1u << 20, false },
    { "channel window full", 0u,       false },
    { "key exchange",        1u << 20, true  },
};
#define SW_WAITS (sizeof(sw_waits) / sizeof(sw_waits[0]))

/* #1695: whatever the writer waits for, a client that goes away ends it. */
static void test_session_write_ends_when_peer_gone(void)
{
    for (size_t i = 0; i < SW_WAITS; i++) {
        TEST_ASSERT_TRUE(sw_start(sw_waits[i].window, true, sw_waits[i].keying));
        const bool early = sw_done_within(200u);
        sshd_test_peer_gone(sw.slot, false);
        const bool ended = sw_done_within(2000u);
        sw_finish();
        TEST_ASSERT_FALSE_MESSAGE(early, sw_waits[i].name);
        TEST_ASSERT_TRUE_MESSAGE(ended, sw_waits[i].name);
    }
}

/* #1814: a client that is there but does not read, or that renews the keys,
 * keeps its session, and the output goes on when it does its part: a chunk
 * that wolfSSH takes counts against the window. */
static void test_session_write_waits_for_live_client(void)
{
    for (size_t i = 0; i < SW_WAITS; i++) {
        TEST_ASSERT_TRUE(sw_start(sw_waits[i].window, true, sw_waits[i].keying));
        const bool early = sw_done_within(200u);
        const bool open = sw.io->is_open(sw.io);
        uint32_t window = sw_waits[i].window;
        if (window == 0u) {
            window = 5000u;
            sshd_test_session_adjust(sw.slot, window);
        }
        sshd_test_session_keying(sw.slot, false);
        /* The send buffer stays full, so one chunk goes: wolfSSH holds it. */
        for (uint32_t t = 0; t < 2000u &&
             sshd_test_session_window(sw.slot) != window - 1024u; t += 10u) {
            sleep_ms(10);
        }
        const uint32_t after = sshd_test_session_window(sw.slot);
        const bool still_open = sw.io->is_open(sw.io);
        sw_finish();
        TEST_ASSERT_FALSE_MESSAGE(early, sw_waits[i].name);
        TEST_ASSERT_TRUE_MESSAGE(open, sw_waits[i].name);
        TEST_ASSERT_TRUE_MESSAGE(after == window - 1024u, sw_waits[i].name);
        TEST_ASSERT_TRUE_MESSAGE(still_open, sw_waits[i].name);
    }
}

static uint64_t sw_ticks(uint32_t ms)
{
    return timer_get_frequency() * ms / 1000u;
}

static bool sw_wait_flag(const volatile bool *flag, uint32_t ms)
{
    for (uint32_t t = 0; t < ms && !*flag; t += 10u) {
        sleep_ms(10);
    }
    return *flag;
}

/* Another session's command that needs the lock. */
static void sw_other_task(void *arg)
{
    (void)arg;
    (void)shell_execute("kill 4000000000");
    sw.other_at = timer_get_count();
    sw.other_done = true;
    task_exit();
}

/* A writer that holds the shell command lock, in one of the ways to wait. */
static bool sw_start_locked(size_t way, uint32_t limit_ms)
{
    shell_io_ssh_test_set_locked_write_limit_ms(limit_ms);
    sw.lock = true;
    sw.other_done = false;
    if (!sw_start(sw_waits[way].window, true, sw_waits[way].keying)) {
        return false;
    }
    return sw_wait_flag(&sw.writing, 5000u);
}

/* Starts the other session's command; call it once the writer has the lock. */
static bool sw_start_other(void)
{
    struct task *t = task_create_with_priority("ssh_other", sw_other_task, NULL,
                                               TASK_PRIORITY_IDLE);
    if (t == NULL) {
        return false;
    }
    task_set_affinity(t, 0);
    scheduler_add_task(t);
    return true;
}

static void sw_finish_locked(bool other)
{
    if (sw.io != NULL) {
        sw_finish();
    }
    if (other) {
        (void)sw_wait_flag(&sw.other_done, 5000u);
    }
    shell_io_ssh_test_set_locked_write_limit_ms(0u);
    sw.lock = false;
}

/* #1814: a client that stops reading loses its session when another command
 * waits for the lock that its command holds, and then that command runs. */
static void test_session_write_limit_frees_lock(void)
{
    const uint32_t limit = 300u;

    for (size_t i = 0; i < SW_WAITS; i++) {
        const char *name = sw_waits[i].name;
        const uint64_t start = timer_get_count();
        const bool other = sw_start_locked(i, limit) && sw_start_other();
        const bool ended = other && sw_done_within(5000u);
        const bool ran = other && sw_wait_flag(&sw.other_done, 5000u);
        const bool open = other && sw.io->is_open(sw.io);
        sw_finish_locked(other);
        TEST_ASSERT_TRUE_MESSAGE(other, name);
        TEST_ASSERT_TRUE_MESSAGE(ended, name);
        TEST_ASSERT_FALSE_MESSAGE(open, name);
        TEST_ASSERT_TRUE_MESSAGE(ran, name);
        TEST_ASSERT_TRUE_MESSAGE(sw.other_at - start >= sw_ticks(limit), name);
    }
}

/* #1814: holding the lock is not enough. While nobody waits for it the paused
 * session stays; a command that comes after the limit then ends it. */
static void test_session_write_limit_needs_waiter(void)
{
    for (size_t i = 0; i < SW_WAITS; i++) {
        const char *name = sw_waits[i].name;
        const bool started = sw_start_locked(i, 100u);
        const bool early = started && sw_done_within(600u);
        const bool open = started && sw.io->is_open(sw.io);
        const bool other = started && sw_start_other();
        const bool ended = other && sw_done_within(5000u);
        const bool ran = other && sw_wait_flag(&sw.other_done, 5000u);
        sw_finish_locked(other);
        TEST_ASSERT_TRUE_MESSAGE(started, name);
        TEST_ASSERT_FALSE_MESSAGE(early, name);
        TEST_ASSERT_TRUE_MESSAGE(open, name);
        TEST_ASSERT_TRUE_MESSAGE(ended, name);
        TEST_ASSERT_TRUE_MESSAGE(ran, name);
    }
}

/* #1814: the limit leaves every session alone that does not hold the lock: one
 * whose output waits, and one that waits for input at the prompt. */
static void test_session_without_lock_outlives_limit(void)
{
    for (size_t i = 0; i <= SW_WAITS; i++) {
        const size_t w = (i < SW_WAITS) ? i : 0u;
        const char *name = (i < SW_WAITS) ? sw_waits[i].name : "at the prompt";
        sw.read = (i == SW_WAITS);
        shell_io_ssh_test_set_locked_write_limit_ms(100u);
        const bool started = sw_start(sw_waits[w].window, true, sw_waits[w].keying);
        const bool ended = started && sw_done_within(600u);
        const bool open = started && sw.io->is_open(sw.io);
        if (started) {
            sw_finish();
        }
        shell_io_ssh_test_set_locked_write_limit_ms(0u);
        sw.read = false;
        TEST_ASSERT_TRUE_MESSAGE(started, name);
        TEST_ASSERT_FALSE_MESSAGE(ended, name);
        TEST_ASSERT_TRUE_MESSAGE(open, name);
    }
}

/* #1814: a paused session is no obstacle to a command that waits for a lock
 * which a third task holds, here the test's own. */
static void test_session_outlives_wait_for_other_holder(void)
{
    for (size_t i = 0; i < SW_WAITS; i++) {
        const char *name = sw_waits[i].name;
        sw.other_done = false;
        const bool locked = shell_mutation_lock();
        const bool other = sw_start_other();
        for (uint32_t t = 0; other && t < 5000u && !shell_mutation_lock_wanted(); t += 10u) {
            sleep_ms(10);
        }
        const bool before = shell_mutation_lock_wanted();
        shell_io_ssh_test_set_locked_write_limit_ms(100u);
        const bool started = sw_start(sw_waits[i].window, true, sw_waits[i].keying);
        const bool ended = started && sw_done_within(600u);
        const bool open = started && sw.io->is_open(sw.io);
        const bool after = shell_mutation_lock_wanted();
        shell_mutation_unlock(locked);
        sw_finish_locked(other);
        TEST_ASSERT_TRUE_MESSAGE(locked && before && after, name);
        TEST_ASSERT_TRUE_MESSAGE(started, name);
        TEST_ASSERT_FALSE_MESSAGE(ended, name);
        TEST_ASSERT_TRUE_MESSAGE(open, name);
        TEST_ASSERT_TRUE_MESSAGE(sw.other_done, name);
    }
}

/* #1814: a slow client keeps the session and the lock: the limit counts from
 * the last output it took, not from the start of the write. The other command
 * comes only after that output, so a busy host can't end the session early. */
static void test_session_write_limit_counts_from_progress(void)
{
    const uint32_t limit = 1000u;
    const uint32_t window = 5000u;
    const uint64_t start = timer_get_count();
    const bool started = sw_start_locked(1u /* window full */, limit);

    while (started && timer_get_count() - start < 2u * sw_ticks(limit)) {
        sleep_ms(10);
    }
    const uint64_t took = timer_get_count();
    if (started) {
        sshd_test_session_adjust(sw.slot, window);
    }
    bool taken = false;     /* one chunk goes, then the send buffer is full */
    for (uint32_t t = 0; started && t < 5000u && !taken; t += 10u) {
        sleep_ms(10);
        taken = sshd_test_session_window(sw.slot) == window - 1024u;
    }
    const bool other = taken && sw_start_other();
    const bool ended = other && sw_done_within(10000u);
    const bool ran = other && sw_wait_flag(&sw.other_done, 5000u);
    sw_finish_locked(other);
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE(taken);
    TEST_ASSERT_TRUE(ended);
    TEST_ASSERT_TRUE(ran);
    TEST_ASSERT_TRUE(sw.other_at - took >= sw_ticks(limit));
}

/* ---- The limit for a client whose command is an SLM prompt (#1814) ---- */

#if defined(ENABLE_BOOT_TESTS)  /* the runtime's test hooks */

/* Defined in runtime/src/slm/golden.rs and runtime/src/lib.rs (tests only). */
extern int32_t rust_slm_golden_open_greedy(uint32_t model, uint32_t max_ctx);
extern uint32_t rust_slm_test_abandon_prompt(uint32_t session_id);
extern void rust_slm_test_hold_at(uint32_t point);
extern uint32_t rust_slm_test_held_at(void);
#define SP_HOLD_PROMPT 1u       /* gate and session taken, before the decode */
#define SP_SESSIONS    4u

static struct {
    uint32_t          tokens;
    size_t            heap;     /* in use after a prompt that ended normally */
    volatile int32_t  rc;
    volatile bool     done;
} sp;

static int32_t sp_token_cb(void *user, uint32_t id, const uint8_t *bytes, size_t len)
{
    (void)user;
    (void)id;
    (void)bytes;
    (void)len;
    sp.tokens++;
    return 1;
}

/* Another session's prompt: three tokens on session 0. */
static int32_t sp_prompt(void)
{
    sp.tokens = 0;
    return rust_slm_prompt_ex(0u, (const uint8_t *)"hi", 2u, SLM_PROMPT_RAW, 3u,
                              sp_token_cb, NULL, NULL);
}

static void sp_teardown(void)
{
    rust_slm_test_hold_at(0u);
    shell_io_ssh_test_set_locked_write_limit_ms(0u);
    sw.command = NULL;
    (void)rust_slm_test_script(NULL, 0u, 0);
    for (uint32_t i = 0; i < SP_SESSIONS; i++) {
        (void)rust_slm_test_abandon_prompt(i);
        (void)rust_slm_session_close(i);
    }
    rust_slm_test_reset();
}

/* The fixture model in session 0; a prompt produces one token over and over
 * until something ends it. */
static bool sp_setup(void)
{
    static uint8_t fixture[16384];
    static const uint32_t script[] = { 'a' };
    size_t size = 0;

    sp_teardown();
    if (rust_slm_test_build_cli_fixture(fixture, sizeof(fixture), &size) != 0 ||
        rust_slm_load((const uint8_t *)"cli", fixture, size) != 0 ||
        rust_slm_golden_open_greedy(0u, 64u) != 0 ||
        rust_slm_session_configure(0u, SLM_GPU_CPU, 1u) != 0 ||
        rust_slm_test_script(script, 1u, 1) != 0 ||
        sp_prompt() != 0 || rust_slm_session_reset(0u) != 0) {
        return false;
    }
    sp.heap = rust_heap_used_bytes();
    return true;
}

/* `slm prompt` without a token limit, as an SSH session runs it. */
static bool sp_start(uint32_t window, bool keying)
{
    sw.command = "slm prompt 0 --raw --max 0 hi";
    return sw_start(window, true, keying);
}

static bool sp_wait_busy(void)
{
    for (uint32_t t = 0; t < 5000u && rust_slm_session_busy(0u) != 1; t += 10u) {
        sleep_ms(10);
    }
    return rust_slm_session_busy(0u) == 1;
}

/* What the ended prompt still holds, or NULL: the next prompt has to run, in
 * the same model session and without a reload. */
static const char *sp_still_held(void)
{
    if (rust_slm_session_needs_reload(0u) != 0) {
        return "the model session needs a reload";
    }
    if (rust_slm_session_busy(0u) != 0) {
        return "the model session is still taken";
    }
    const int32_t rc = sp_prompt();
    if (rc == SLM_ERR_BUSY) {
        return "the prompt gate is still closed";
    }
    if (rc != 0 || sp.tokens != 3u) {
        return "the next prompt did not run";
    }
    if (rust_slm_session_reset(0u) != 0 || rust_heap_used_bytes() != sp.heap) {
        return "memory lost";
    }
    return NULL;
}

/* A prompt refuses every other one, so a client that stops reading in it is
 * given up without anyone waiting for a lock. The prompt ends as `slm stop`
 * ends it: everything released, and the next one runs. */
static void test_session_prompt_ends_when_client_stalls(void)
{
    for (size_t i = 0; i < SW_WAITS; i++) {
        const char *name = sw_waits[i].name;
        const bool ready = sp_setup();
        /* What a task that ended still held is taken back by the next prompt
         * (rust_slm_recover_killed), which would hide a missing release. */
        sw.stay = true;
        const bool started = ready && sp_start(sw_waits[i].window, sw_waits[i].keying);
        const bool busy = started && sp_wait_busy();
        const bool early = busy && sw_done_within(300u);
        const int32_t refused = busy ? sp_prompt() : 0;
        const bool open_before = busy && sw.io->is_open(sw.io);
        shell_io_ssh_test_set_locked_write_limit_ms(100u);
        const bool ended = busy && sw_done_within(5000u);
        const bool open = started && sw.io->is_open(sw.io);
        SlmStatsC st = { 0 };
        const int32_t stats = rust_slm_stats(0u, &st);
        const char *held = ended ? sp_still_held() : NULL;
        sw.stay = false;
        if (started) {
            sw_finish();
        }
        sp_teardown();
        TEST_ASSERT_TRUE_MESSAGE(busy, name);
        TEST_ASSERT_FALSE_MESSAGE(early, name);
        TEST_ASSERT_TRUE_MESSAGE(open_before, name);
        TEST_ASSERT_TRUE_MESSAGE(refused == SLM_ERR_BUSY, name);
        TEST_ASSERT_TRUE_MESSAGE(ended, name);
        TEST_ASSERT_FALSE_MESSAGE(open, name);
        TEST_ASSERT_TRUE_MESSAGE(held == NULL, held);
        TEST_ASSERT_TRUE_MESSAGE(stats == 0 && st.last_stop_reason == SLM_STOP_USER,
                                 name);
    }
}

/* The client reads from now on and has room for `window` bytes; true once
 * output has come. */
static bool sp_client_reads(uint32_t window)
{
    sshd_test_session_reads(sw.slot);
    sshd_test_session_adjust(sw.slot, window);
    for (uint32_t t = 0; t < 5000u; t += 10u) {
        const uint32_t left = sshd_test_session_window(sw.slot);
        if (left > 0u && left < window) {
            return true;
        }
        sleep_ms(10);
    }
    return false;
}

/* Lets a prompt that is still running end as `slm stop` does. */
static bool sp_stop(void)
{
    (void)rust_slm_stop(0u);
    return sw_done_within(5000u);
}

/* However long the prompt runs, a client that keeps reading keeps it. */
static void test_session_prompt_goes_on_while_client_reads(void)
{
    const uint32_t limit = 300u;
    const bool started = sp_setup() && sp_start(0u, false);
    const bool output = started && sp_client_reads(1u << 30);
    shell_io_ssh_test_set_locked_write_limit_ms(limit);
    const bool early = started && sw_done_within(5u * limit);
    const uint32_t at = started ? sshd_test_session_window(sw.slot) : 0u;
    const bool more = started && !sw_done_within(limit) &&
                      sshd_test_session_window(sw.slot) < at;
    const bool ended = started && sp_stop();
    const bool open = started && sw.io->is_open(sw.io);
    const char *held = ended ? sp_still_held() : NULL;
    if (started) {
        sw_finish();
    }
    sp_teardown();
    TEST_ASSERT_TRUE(output);
    TEST_ASSERT_FALSE_MESSAGE(early, "ended while the client read");
    TEST_ASSERT_TRUE_MESSAGE(more, "no output");
    TEST_ASSERT_TRUE(ended);
    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_TRUE_MESSAGE(held == NULL, held);
}

/* A client that takes one byte now and then is slow, not stalled: each byte
 * starts the limit again. */
static void test_session_prompt_goes_on_for_slow_client(void)
{
    const uint32_t limit = 2000u;
    const bool ready = sp_setup();
    shell_io_ssh_test_set_locked_write_limit_ms(limit);
    const bool started = ready && sp_start(0u, false);
    const uint64_t start = timer_get_count();
    uint32_t given = 0;
    uint32_t taken = 0;
    if (started) {
        sshd_test_session_reads(sw.slot);
    }
    while (started && !sw.done && timer_get_count() - start < 3u * sw_ticks(limit)) {
        sshd_test_session_adjust(sw.slot, 1u);
        given++;
        sleep_ms(limit / 8u);
        taken += sshd_test_session_window(sw.slot) == 0u ? 1u : 0u;
    }
    const bool early = started && sw.done;
    const bool open = started && sw.io->is_open(sw.io);
    if (started) {
        (void)rust_slm_stop(0u);
        sshd_test_session_adjust(sw.slot, 1u << 20);
    }
    const bool ended = started && sw_done_within(5000u);
    if (started) {
        sw_finish();
    }
    sp_teardown();
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_FALSE_MESSAGE(early, "a slow client's prompt ended");
    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_TRUE_MESSAGE(given > 1u && taken > 1u, "no output taken");
    TEST_ASSERT_TRUE(ended);
}

/* Time in which the prompt has nothing to print, as in a long prefill, does
 * not count, also when the first output then has to wait for the client. */
static void test_session_prompt_silence_does_not_count(void)
{
    const uint32_t limit = 2000u;
    const bool ready = sp_setup();
    shell_io_ssh_test_set_locked_write_limit_ms(limit);
    rust_slm_test_hold_at(SP_HOLD_PROMPT);
    const bool started = ready && sp_start(0u, false);
    for (uint32_t t = 0; started && t < 5000u &&
         rust_slm_test_held_at() != SP_HOLD_PROMPT; t += 10u) {
        sleep_ms(10);
    }
    const bool held = started && rust_slm_test_held_at() == SP_HOLD_PROMPT;
    /* Single sleeps: the many short ones of sw_done_within() add up to more
     * than the limit on a busy host. */
    if (held) {
        sleep_ms(limit + limit / 4u);
    }
    const bool early = sw.done;
    rust_slm_test_hold_at(0u);
    if (held) {
        sleep_ms(limit / 8u);
    }
    const bool at_output = sw.done;
    const bool output = started && sp_client_reads(1u << 20);
    const bool open = started && sw.io->is_open(sw.io);
    const bool ended = started && sp_stop();
    if (started) {
        sw_finish();
    }
    sp_teardown();
    TEST_ASSERT_TRUE(held);
    TEST_ASSERT_FALSE_MESSAGE(early, "ended without output to send");
    TEST_ASSERT_FALSE_MESSAGE(at_output, "the silence counted");
    TEST_ASSERT_TRUE(output);
    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_TRUE(ended);
}

static void sp_other_task(void *arg)
{
    (void)arg;
    sp.rc = sp_prompt();
    sp.done = true;
    task_exit();
}

/* Only the session whose own prompt runs is in the way. One whose prompt was
 * refused, because another task's runs, may wait with its message. */
static void test_session_prompt_refused_outlives_limit(void)
{
    const bool ready = sp_setup();
    sp.done = false;
    sp.rc = -99;
    rust_slm_test_hold_at(SP_HOLD_PROMPT);
    struct task *t = !ready ? NULL :
        task_create_with_priority("slm_other", sp_other_task, NULL,
                                  TASK_PRIORITY_IDLE);
    if (t != NULL) {
        task_set_affinity(t, 0);
        scheduler_add_task(t);
    }
    const bool busy = t != NULL && sp_wait_busy();
    shell_io_ssh_test_set_locked_write_limit_ms(100u);
    const bool started = busy && sp_start(0u, false);
    const bool ended = started && sw_done_within(600u);
    const bool open = started && sw.io->is_open(sw.io);
    const bool still = rust_slm_session_busy(0u) == 1;
    if (started) {
        sw_finish();
    }
    rust_slm_test_hold_at(0u);
    const bool ran = t != NULL && sw_wait_flag(&sp.done, 5000u);
    sp_teardown();
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE(still);
    TEST_ASSERT_FALSE(ended);
    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_TRUE(ran);
    TEST_ASSERT_EQUAL_INT(0, sp.rc);
}

#endif /* ENABLE_BOOT_TESTS */

static void test_ring_push_to_full_caps_at_capacity(void)
{
    sshd_test_release_all_slots();
    void *c = sshd_test_take_slot();
    TEST_ASSERT_NOT_NULL(c);

    size_t cap = sshd_test_ring_capacity();
    TEST_ASSERT_TRUE(cap > 0);

    /* Fill the ring with a known pattern. */
    uint8_t byte = 0xA5;
    size_t  filled = 0;
    while (filled < cap) {
        size_t pushed = sshd_test_ring_push(c, &byte, 1);
        TEST_ASSERT_EQUAL_UINT(1, pushed);
        filled++;
    }
    TEST_ASSERT_EQUAL_UINT(0, sshd_test_ring_free(c));

    /* One more byte must NOT fit — this is the invariant the Critical
     * on_tcp_recv finding relied on. */
    size_t over = sshd_test_ring_push(c, &byte, 1);
    TEST_ASSERT_EQUAL_UINT(0, over);

    /* Drain everything; ring goes back to empty. */
    uint8_t scratch[256];
    size_t drained = 0;
    while (drained < cap) {
        size_t got = sshd_test_ring_pop(c, scratch,
                                        (sizeof(scratch) < cap - drained)
                                            ? sizeof(scratch)
                                            : (cap - drained));
        TEST_ASSERT_TRUE(got > 0);
        drained += got;
    }
    TEST_ASSERT_EQUAL_UINT(cap, sshd_test_ring_free(c));

    sshd_test_release_slot(c);
}

static void test_ring_partial_push_returns_pushed_count(void)
{
    sshd_test_release_all_slots();
    void *c = sshd_test_take_slot();
    TEST_ASSERT_NOT_NULL(c);

    size_t cap = sshd_test_ring_capacity();
    /* Push 10 bytes shy of full. */
    uint8_t filler[256];
    memset(filler, 0x5A, sizeof(filler));
    size_t headroom = cap - 10u;
    size_t pushed_total = 0;
    while (pushed_total < headroom) {
        size_t want = headroom - pushed_total;
        if (want > sizeof(filler)) want = sizeof(filler);
        size_t got = sshd_test_ring_push(c, filler, want);
        TEST_ASSERT_EQUAL_UINT(want, got);
        pushed_total += got;
    }
    TEST_ASSERT_EQUAL_UINT(10, sshd_test_ring_free(c));

    /* Ask to push 30 bytes — only 10 should fit; return value must
     * reflect that. The lwIP callback uses this return value to
     * know which bytes to keep for later. A buggy implementation that
     * returned the full request size would silently lose the 20
     * uncopied bytes. */
    uint8_t extra[30];
    memset(extra, 0x99, sizeof(extra));
    size_t partial = sshd_test_ring_push(c, extra, sizeof(extra));
    TEST_ASSERT_EQUAL_UINT(10, partial);
    TEST_ASSERT_EQUAL_UINT(0, sshd_test_ring_free(c));

    sshd_test_release_slot(c);
}

static void test_ring_wraps_around(void)
{
    sshd_test_release_all_slots();
    void *c = sshd_test_take_slot();
    TEST_ASSERT_NOT_NULL(c);

    size_t cap = sshd_test_ring_capacity();
    /* Walk head + tail past the buffer end twice. Use a chunk size
     * that isn't a clean divisor of capacity so the wrap lands at a
     * non-trivial offset. */
    uint8_t chunk_in[97];
    uint8_t chunk_out[97];
    for (size_t i = 0; i < sizeof(chunk_in); i++) {
        chunk_in[i] = (uint8_t)(i + 1);
    }

    size_t iterations = (cap * 2u + sizeof(chunk_in) - 1u) / sizeof(chunk_in);
    for (size_t k = 0; k < iterations; k++) {
        size_t pushed = sshd_test_ring_push(c, chunk_in, sizeof(chunk_in));
        TEST_ASSERT_EQUAL_UINT(sizeof(chunk_in), pushed);
        memset(chunk_out, 0, sizeof(chunk_out));
        size_t popped = sshd_test_ring_pop(c, chunk_out, sizeof(chunk_out));
        TEST_ASSERT_EQUAL_UINT(sizeof(chunk_in), popped);
        TEST_ASSERT_EQUAL_MEMORY(chunk_in, chunk_out, sizeof(chunk_in));
    }

    sshd_test_release_slot(c);
}

/* #1067: the pre-auth deadline drops a connection that hasn't finished
 * KEX + auth in SSHD_PREAUTH_TIMEOUT_S, survives counter wrap, and
 * never fires when the counter frequency is unknown. */
static void test_preauth_deadline(void)
{
    const uint64_t freq = 1000000u;   /* 1 MHz counter */
    const uint32_t lim  = sshd_test_preauth_timeout_s();
    TEST_ASSERT_TRUE(lim >= 30u && lim <= 300u);

    TEST_ASSERT_FALSE(sshd_test_preauth_expired(0, 0, freq, lim));
    TEST_ASSERT_FALSE(sshd_test_preauth_expired(0, freq * lim - 1u, freq, lim));
    TEST_ASSERT_TRUE(sshd_test_preauth_expired(0, freq * lim, freq, lim));

    /* Start just before the counter wraps; elapsed time is still small. */
    uint64_t start = UINT64_MAX - 10u;
    TEST_ASSERT_FALSE(sshd_test_preauth_expired(start, start + 100u, freq, lim));
    TEST_ASSERT_TRUE(sshd_test_preauth_expired(start, start + freq * lim, freq, lim));

    /* Unknown frequency: never expire rather than drop everything. */
    TEST_ASSERT_FALSE(sshd_test_preauth_expired(0, UINT64_MAX, 0, lim));
}

static void test_slot_pool_respects_max_sessions(void)
{
    sshd_test_release_all_slots();
    /* Take all available slots, confirm the next one is NULL, then
     * release them. SSHD_MAX_SESSIONS is the cap; the test stops
     * at SSHD_MAX_SESSIONS + 1 to confirm the failure mode. */
    void *slots[SSHD_MAX_SESSIONS + 1];
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        slots[i] = sshd_test_take_slot();
        TEST_ASSERT_NOT_NULL(slots[i]);
    }
    slots[SSHD_MAX_SESSIONS] = sshd_test_take_slot();
    TEST_ASSERT_NULL(slots[SSHD_MAX_SESSIONS]);

    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        sshd_test_release_slot(slots[i]);
    }
    /* After release, the pool must accept new takes again. */
    void *recheck = sshd_test_take_slot();
    TEST_ASSERT_NOT_NULL(recheck);
    sshd_test_release_slot(recheck);
}

/* ============================================================================
 * #1355: `sshd status`, `sshd fingerprint` and `adduser` write to the
 * session that ran them (they printed to the UART only, so a TCP or SSH
 * shell got nothing). Each verb runs with a capturing session bound to
 * the test task; before the fix the capture stayed empty.
 * ============================================================================ */

#define VERB_CAP_SIZE 512

struct verb_cap {
    char   buf[VERB_CAP_SIZE];
    size_t len;
};

static int verb_cap_read(struct shell_io *io)
{
    (void)io;
    return -1;
}

static void verb_cap_write(struct shell_io *io, const char *buf, size_t len)
{
    struct verb_cap *c = (struct verb_cap *)io->ctx;
    for (size_t i = 0; i < len && c->len + 1 < VERB_CAP_SIZE; i++) {
        c->buf[c->len++] = buf[i];
    }
    c->buf[c->len] = '\0';
}

static void verb_cap_flush(struct shell_io *io)
{
    (void)io;
}

static void verb_cap_close(struct shell_io *io)
{
    (void)io;
}

static bool verb_cap_is_open(struct shell_io *io)
{
    (void)io;
    return true;
}

static void verb_cap_io(struct shell_io *io, struct verb_cap *cap)
{
    memset(io, 0, sizeof(*io));
    io->read_char     = verb_cap_read;
    io->try_read_char = verb_cap_read;
    io->write         = verb_cap_write;
    io->flush         = verb_cap_flush;
    io->close         = verb_cap_close;
    io->is_open       = verb_cap_is_open;
    io->ctx           = cap;
    cap->len = 0;
    cap->buf[0] = '\0';
}

/* Run one verb, or with `verb` NULL one command line through the shell's
 * dispatcher, in a session from the pool, bound to the running task: all
 * that tcp_shell_server.c (telnet) and sshd.c (SSH) do for theirs, so
 * without `as_console` this is a network session. With `as_console` the
 * session stands in for the serial console (test kernels only). The output
 * is captured; returns what the command returned. The session is this
 * task's alone, so nothing else reads its `io` while the command sleeps
 * (#1638), and the task's own binding is put back as it was afterwards, no
 * binding included. */
static int run_in_pool_session(bool as_console, int (*verb)(int, char **), int argc,
                               char **argv, const char *line, struct verb_cap *cap)
{
    struct shell_io io;
    verb_cap_io(&io, cap);

    struct shell_session *s = shell_session_alloc();
    if (s == NULL) {
        unity_fail(__FILE__, __LINE__, "no free shell session");
        return -100;            /* no command returns this */
    }
    s->io = &io;
    struct task *t = task_current();
    struct shell_session *was = shell_session_bound(t);
    shell_session_bind(t, s);
    if (as_console) {
        shell_session_test_set_console_stand_in(s);
    }
    const int rc = verb ? verb(argc, argv) : shell_execute(line);
    shell_session_test_set_console_stand_in(NULL);
    shell_session_unbind(t);
    shell_session_rebind(t, was);
    s->io = NULL;
    shell_session_free(s);
    return rc;
}

static int run_in_net_session(int (*verb)(int, char **), int argc, char **argv,
                              const char *line, struct verb_cap *cap)
{
    return run_in_pool_session(false, verb, argc, argv, line, cap);
}

static void run_captured(int (*verb)(int, char **), int argc, char **argv,
                         struct verb_cap *cap)
{
    (void)run_in_net_session(verb, argc, argv, NULL, cap);
}

/* The same as the serial console, with the output captured: a pool session
 * that stands in for the console session. The live console session is not
 * touched: the console's shell task and every task without a session use
 * its `io` whenever the command sleeps, and it has an owner (#1638). */
static int run_on_console(int (*verb)(int, char **), int argc, char **argv,
                          const char *line, struct verb_cap *cap)
{
    return run_in_pool_session(true, verb, argc, argv, line, cap);
}

/* One command line with the running task bound to the live console session,
 * as the console's shell task is (shell_run): the binding the handlers
 * check on a board. Only the binding changes; the output goes to the UART
 * and the session's owner is put back. */
static int run_on_live_console(const char *line)
{
    struct shell_session *con = shell_session_console();
    struct task *t = task_current();
    struct task *owner = con->owner_task;
    struct shell_session *was = shell_session_bound(t);
    shell_session_bind(t, con);
    const int rc = shell_execute(line);
    shell_session_unbind(t);
    shell_session_rebind(t, was);
    con->owner_task = owner;
    return rc;
}

static void test_sshd_status_writes_to_session(void)
{
    struct verb_cap cap;
    char *argv[] = { "sshd", "status", NULL };
    run_captured(cmd_sshd, 2, argv, &cap);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap.buf, "sshd: "), cap.buf);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, "port="));
}

static void test_sshd_fingerprint_writes_to_session(void)
{
    /* Either the SHA256 fingerprint (a key is loaded) or the "no host
     * key" line: both must reach the session. */
    struct verb_cap cap;
    char *argv[] = { "sshd", "fingerprint", NULL };
    run_captured(cmd_sshd, 2, argv, &cap);
    TEST_ASSERT_TRUE_MESSAGE(strstr(cap.buf, "SHA256:") != NULL ||
                             strstr(cap.buf, "no host key") != NULL, cap.buf);
}

static void test_adduser_writes_to_session(void)
{
    /* A name longer than PASSWD_MAX_USERNAME_LEN is refused before the
     * password file is read, so this needs no /mnt/files mount. */
    char name[PASSWD_MAX_USERNAME_LEN + 8u + 1u];
    memset(name, 'u', sizeof(name) - 1u);
    name[sizeof(name) - 1u] = '\0';
    /* On the console session, the only one where adduser runs (#1518). */
    struct verb_cap cap;
    char *argv[] = { "adduser", name, "pw", NULL };
    (void)run_on_console(cmd_adduser, 3, argv, NULL, &cap);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap.buf, "adduser "), cap.buf);
    TEST_ASSERT_NOT_NULL(strstr(cap.buf, ": bad argument"));

    char *usage[] = { "adduser", NULL };
    (void)run_on_console(cmd_adduser, 1, usage, NULL, &cap);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap.buf, "usage: adduser"), cap.buf);

    /* A network session gets the refusal in its own output too. */
    run_captured(cmd_adduser, 3, argv, &cap);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(cap.buf, "adduser: refused"), cap.buf);
}

/* ============================================================================
 * #1518: adduser, passwd and deluser run on the serial console only.
 *
 * They ran in every session. A telnet session needs no login, so anyone who
 * reached port 2323 could add an SSH user or reset any password and then log
 * in over SSH. Each test starts from two users made through the library
 * (alice, bob) and checks the user file afterwards, not only the reply.
 * review-2 NET-7 (names the file cannot hold) is checked through the same
 * verbs at the end.
 * ============================================================================ */

#define UM_FILE "/etc/passwd"

extern shell_cmd_t external_commands[];
extern int num_external_commands;

/* The commands are registered by shell_init() in the shell task, which a
 * filtered run can get ahead of: give that task time, and register them
 * here only if it never ran (as test_net_http.c does). */
static void um_commands_registered(void)
{
    for (uint32_t t = 0; t <= 3000u; t += 10u) {
        for (int i = 0; i < num_external_commands; i++) {
            if (strcmp(external_commands[i].name, "adduser") == 0) {
                return;
            }
        }
        sleep_ms(10);
    }
    net_shell_init();
}

/* The session the test task was bound to before um_begin(): the tests run
 * from a task without one, and under `ktest` the task is the caller's. */
static struct shell_session *um_was_bound;

/* The password file as a test found it: `len` bytes, or absent. Under
 * `ktest` on a board this is the board's real file, with its accounts. */
struct um_kept {
    int     len;                /* -1: no such file */
    uint8_t data[8192];
};
static struct um_kept um_found;
static bool um_have_found;

/* 0, or -1 when the file cannot be kept whole (unreadable, or larger than
 * the buffer); then nothing may be changed. */
static int um_keep(struct lfs_mount *m, struct um_kept *k)
{
    k->len = -1;
    int fd = littlefs_file_open(m, UM_FILE, LFS_O_RDONLY);
    if (fd == LFS_ERR_NOENT) {
        return 0;
    }
    if (fd < 0) {
        return -1;
    }
    const int size = littlefs_file_size(m, fd);
    int n = -1;
    if (size >= 0 && (size_t)size <= sizeof(k->data)) {
        n = littlefs_file_read(m, fd, k->data, sizeof(k->data));
    }
    (void)littlefs_file_close(m, fd);
    if (n != size) {
        return -1;
    }
    k->len = n;
    return 0;
}

static bool um_put_back(struct lfs_mount *m, const struct um_kept *k)
{
    if (k->len < 0) {
        const int rc = littlefs_remove(m, UM_FILE);
        return rc == 0 || rc == LFS_ERR_NOENT;
    }
    return littlefs_put_file(m, UM_FILE, k->data, (size_t)k->len) == 0;
}

static void um_end(struct lfs_mount *m);

static struct lfs_mount *um_begin(void)
{
    um_commands_registered();
    const char *sub = NULL;
    struct lfs_mount *m = (struct lfs_mount *)vfs_get_mount_ctx("/mnt/files", &sub);
    if (!m) {
        unity_fail(__FILE__, __LINE__, "/mnt/files is not mounted");
        return NULL;
    }
    /* Before anything is changed: the file as it is, to put back. */
    if (um_keep(m, &um_found) != 0) {
        unity_fail(__FILE__, __LINE__, "the password file could not be kept "
                   "(unreadable or over 8 KB); nothing was changed");
        return NULL;
    }
    um_have_found = true;
#if defined(ENABLE_BOOT_TESTS)
    passwd_test_log2_n = 10;    /* a hash at the real cost takes ~10 s here */
#endif
    um_was_bound = shell_session_bound(task_current());
    (void)shell_session_unbind(task_current());
    (void)littlefs_remove(m, UM_FILE);
    if (passwd_adduser("alice", "alice-pw") != PASSWD_OK ||
        passwd_adduser("bob", "bob-pw") != PASSWD_OK) {
        um_end(m);
        unity_fail(__FILE__, __LINE__, "could not make the two test users");
        return NULL;
    }
    return m;
}

static int um_read(struct lfs_mount *m, char *buf, size_t cap)
{
    int fd = littlefs_file_open(m, UM_FILE, LFS_O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    int n = littlefs_file_read(m, fd, buf, cap);
    (void)littlefs_file_close(m, fd);
    return n;
}

/* Ends every test that um_begin() started, on every exit, a failed setup
 * included: the password file holds the bytes it held before (or is absent
 * again), and the copy of its hashes is wiped. */
static void um_end(struct lfs_mount *m)
{
    bool back = true;
    if (um_have_found) {
        back = um_put_back(m, &um_found);
        um_have_found = false;
    }
    memset(um_found.data, 0, sizeof(um_found.data));
    um_found.len = -1;
    if (!back) {
        unity_fail(__FILE__, __LINE__, "the password file was not put back");
    }
    shell_session_rebind(task_current(), um_was_bound);
    um_was_bound = NULL;
#if defined(ENABLE_BOOT_TESTS)
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
#endif
}

struct um_result {
    int  rc[3];                 /* adduser, passwd, deluser */
    bool said_refused[3];
    bool file_same;
    int  mallory, alice_old, alice_new, bob;
};

static const char *const um_lines[3] = {
    "adduser mallory mallory-pw",
    "passwd alice changed",
    "deluser bob",
};
static const char *const um_refusals[3] = {
    "adduser: refused: user management runs on the serial console only",
    "passwd: refused: user management runs on the serial console only",
    "deluser: refused: user management runs on the serial console only",
};

static void um_check_refused(const struct um_result *r)
{
    for (int i = 0; i < 3; i++) {
        if (r->rc[i] != PASSWD_E_NOT_CONSOLE) {
            uart_printf("  %s: returned %d, expected %d (refused)\n", um_lines[i],
                        r->rc[i], (int)PASSWD_E_NOT_CONSOLE);
        }
        TEST_ASSERT_TRUE_MESSAGE(r->rc[i] == PASSWD_E_NOT_CONSOLE, um_lines[i]);
        TEST_ASSERT_TRUE_MESSAGE(r->said_refused[i], um_lines[i]);
    }
    TEST_ASSERT_TRUE_MESSAGE(r->file_same, "the user file changed");
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, r->mallory);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, r->alice_old);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_WRONG, r->alice_new);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, r->bob);
}

static void um_logins(struct um_result *r)
{
    r->mallory   = passwd_verify("mallory", "mallory-pw");
    r->alice_old = passwd_verify("alice", "alice-pw");
    r->alice_new = passwd_verify("alice", "changed");
    r->bob       = passwd_verify("bob", "bob-pw");
}

/* A telnet or SSH session (a pool session bound to its task): the three
 * commands, typed as command lines, are refused and change nothing. */
static void test_user_mgmt_refused_in_network_session(void)
{
    static char before[1024], after[1024];
    struct um_result r;
    struct verb_cap cap;
    struct lfs_mount *m = um_begin();
    if (!m) {
        return;
    }
    const int blen = um_read(m, before, sizeof(before));
    for (int i = 0; i < 3; i++) {
        r.rc[i] = run_in_net_session(NULL, 0, NULL, um_lines[i], &cap);
        r.said_refused[i] = strstr(cap.buf, um_refusals[i]) != NULL;
    }
    const int alen = um_read(m, after, sizeof(after));
    r.file_same = blen > 0 && alen == blen && memcmp(before, after, (size_t)blen) == 0;
    um_logins(&r);
    um_end(m);
    um_check_refused(&r);
}

/* The same in a session whose I/O is sshd's own (a slot with a wolfSSH
 * object and one open channel, as after a login), each command run by the
 * shell's dispatcher in a session task. The client is gone, so the replies
 * are not read here: the return value and the user file are. */
static void um_ssh_session_refused(bool hold_shell_lock)
{
    static char before[1024], after[1024];
    struct um_result r;
    struct lfs_mount *m = um_begin();
    if (!m) {
        return;
    }
    memset(&r, 0, sizeof(r));
    const int blen = um_read(m, before, sizeof(before));
    /* False when the task holds it already (under `ktest`). */
    const bool locked = hold_shell_lock && shell_mutation_lock();
    bool ran = true;
    for (int i = 0; i < 3 && ran; i++) {
        sw.command = um_lines[i];
        sw.command_rc = 0;
        ran = sw_start(64u * 1024u, false, false);
        if (ran) {
            /* The session task runs a `mutates` command, which takes the
             * shell mutation lock. Under `ktest` this task holds that lock
             * (ktest is a `mutates` command too): give it up for the wait,
             * as a command that blocks on input does (#1103). */
            const bool paused = shell_mutation_pause();
            ran = sw_done_within(5000u);
            r.rc[i] = sw.command_rc;
            sw_finish();
            shell_mutation_resume(paused);
        }
        r.said_refused[i] = true;       /* not read, see above */
    }
    sw.command = NULL;
    shell_mutation_unlock(locked);
    const int alen = um_read(m, after, sizeof(after));
    r.file_same = blen > 0 && alen == blen && memcmp(before, after, (size_t)blen) == 0;
    um_logins(&r);
    um_end(m);
    TEST_ASSERT_TRUE_MESSAGE(ran, "the SSH session task did not run the command");
    um_check_refused(&r);
}

static void test_user_mgmt_refused_in_ssh_session(void)
{
    um_ssh_session_refused(false);
}

/* The same with the shell mutation lock held by the test's task, as it is
 * when `ktest` runs the test above: the session task's command needs that
 * lock, and the test waited for it while holding it (5 s, then a failure). */
static void test_user_mgmt_refused_in_ssh_session_under_shell_lock(void)
{
    um_ssh_session_refused(true);
}

/* A task with no session of its own, such as one a telnet session starts
 * with slm.task_create: shell_session_current() gives it the console
 * session, and it must still be refused. */
static void test_user_mgmt_refused_for_task_without_session(void)
{
    static char before[1024], after[1024];
    struct um_result r;
    struct lfs_mount *m = um_begin();
    if (!m) {
        return;
    }
    const int blen = um_read(m, before, sizeof(before));
    const bool looks_like_console = shell_session_current() == shell_session_console();
    for (int i = 0; i < 3; i++) {
        r.rc[i] = shell_execute(um_lines[i]);
        r.said_refused[i] = true;       /* goes to the UART */
    }
    const int alen = um_read(m, after, sizeof(after));
    r.file_same = blen > 0 && alen == blen && memcmp(before, after, (size_t)blen) == 0;
    um_logins(&r);
    um_end(m);
    TEST_ASSERT_TRUE_MESSAGE(looks_like_console,
                             "the test task has a session; this proves nothing");
    um_check_refused(&r);
}

/* On the serial console's session the three commands work. */
static void test_user_mgmt_runs_on_console(void)
{
    struct verb_cap cap;
    struct lfs_mount *m = um_begin();
    if (!m) {
        return;
    }
    int rc[3];
    bool said_ok[3];
    static const char *const ok[3] = {
        "adduser mallory: ok", "passwd alice: ok", "deluser bob: ok",
    };
    for (int i = 0; i < 3; i++) {
        rc[i] = run_on_console(NULL, 0, NULL, um_lines[i], &cap);
        said_ok[i] = strstr(cap.buf, ok[i]) != NULL;
    }
    struct um_result r;
    um_logins(&r);
    um_end(m);
    for (int i = 0; i < 3; i++) {
        if (rc[i] != PASSWD_OK) {
            uart_printf("  %s: returned %d on the console\n", um_lines[i], rc[i]);
        }
        TEST_ASSERT_TRUE_MESSAGE(rc[i] == PASSWD_OK, um_lines[i]);
        TEST_ASSERT_TRUE_MESSAGE(said_ok[i], um_lines[i]);
    }
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, r.mallory);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_WRONG, r.alice_old);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, r.alice_new);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, r.bob);
}

/* The same with the task bound to the live console session, the binding the
 * console's shell task has on a board (the test above uses a stand-in so
 * that it can read the replies). The replies go to the UART here; the
 * return values and the logins are checked. The task has its own binding
 * back afterwards and is not the console any more. */
static void test_user_mgmt_runs_on_live_console_binding(void)
{
    struct lfs_mount *m = um_begin();
    if (!m) {
        return;
    }
    int rc[3];
    for (int i = 0; i < 3; i++) {
        rc[i] = run_on_live_console(um_lines[i]);
    }
    const bool still_console = shell_session_on_console();
    const int after = shell_execute("adduser mallory2 pw");
    struct um_result r;
    um_logins(&r);
    um_end(m);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE_MESSAGE(rc[i] == PASSWD_OK, um_lines[i]);
    }
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, r.mallory);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_WRONG, r.alice_old);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, r.alice_new);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, r.bob);
    TEST_ASSERT_FALSE_MESSAGE(still_console, "the test task is still the console");
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_CONSOLE, after);
}

/* review-2 NET-7, through the verbs on the console: a name that is empty,
 * starts with '#' or contains ':' is refused by adduser and by passwd with
 * an error (they printed "ok" and wrote a line no login could match), and
 * the user file is unchanged. A valid name still works with both. */
static void test_user_mgmt_bad_names_refused(void)
{
    static char before[1024], after[1024];
    static char msg[160];
    struct verb_cap cap;
    struct lfs_mount *m = um_begin();
    if (!m) {
        return;
    }
    static char empty[] = "", hash[] = "#carol", colon[] = "ca:rol", pw[] = "pw";
    char *const bad[3] = { empty, hash, colon };
    static char add[] = "adduser", set[] = "passwd";
    const int blen = um_read(m, before, sizeof(before));
    if (blen <= 0) {
        /* Nothing to compare with, and no length to hand to memcmp. */
        um_end(m);
        TEST_FAIL_MESSAGE("the user file could not be read before the commands");
        return;
    }
    const char *failed = NULL;
    for (int v = 0; v < 2 && !failed; v++) {
        for (int i = 0; i < 3 && !failed; i++) {
            char *argv[] = { v ? set : add, bad[i], pw, NULL };
            const int rc = run_on_console(v ? cmd_passwd : cmd_adduser, 3, argv, NULL, &cap);
            const int alen = um_read(m, after, sizeof(after));
            if (rc != PASSWD_E_BAD_NAME || strstr(cap.buf, ": bad user name") == NULL ||
                strstr(cap.buf, ": ok") != NULL || alen != blen ||
                memcmp(before, after, (size_t)blen) != 0) {
                uart_snprintf(msg, sizeof(msg), "%s \"%s\": rc=%d, file %d bytes (was %d): %s",
                              argv[0], bad[i], rc, alen, blen, cap.buf);
                failed = msg;
            }
        }
    }
    static char carol[] = "carol", pw2[] = "pw2";
    char *good_add[] = { add, carol, pw, NULL };
    char *good_set[] = { set, carol, pw2, NULL };
    const int add_rc = run_on_console(cmd_adduser, 3, good_add, NULL, &cap);
    const int set_rc = run_on_console(cmd_passwd, 3, good_set, NULL, &cap);
    const int carol_login = passwd_verify("carol", "pw2");
    um_end(m);

    TEST_ASSERT_TRUE_MESSAGE(failed == NULL, failed);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, add_rc);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, set_rc);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, carol_login);
}

/* The user-management fixture itself: a password file with accounts in it
 * before a test holds the same bytes after it, and a mount without the file
 * has none afterwards. (um_begin() removed the file and um_end() removed it
 * again: run with `ktest` on a board, the tests deleted its accounts.) */
static void test_user_mgmt_fixture_puts_password_file_back(void)
{
    static const char accounts[] =
        "# two accounts and a comment, as a board might hold\n"
        "carol:10:8:1:c2FsdHNhbHRzYWx0c2FsdA==:aGFzaGhhc2hoYXNoaGFzaGhhc2g=\n"
        "dave:10:8:1:c2FsdHNhbHRzYWx0c2FsdA==:aGFzaGhhc2hoYXNoaGFzaGhhc2g=";
    static struct um_kept real, after_seeded, after_absent;
    struct verb_cap cap;
    const char *sub = NULL;
    struct lfs_mount *m = (struct lfs_mount *)vfs_get_mount_ctx("/mnt/files", &sub);
    if (!m) {
        TEST_FAIL_MESSAGE("/mnt/files is not mounted");
        return;
    }
    if (um_keep(m, &real) != 0) {
        TEST_FAIL_MESSAGE("the password file could not be kept; nothing was changed");
        return;
    }
    (void)littlefs_mkdir(m, "/etc");

    /* Accounts present beforehand; the test in between changes the file. */
    const int seeded = littlefs_put_file(m, UM_FILE, accounts, sizeof(accounts) - 1u);
    int changed_rc = -1, kept_seeded = -1;
    struct lfs_mount *began = (seeded == 0) ? um_begin() : NULL;
    if (began) {
        changed_rc = run_on_console(NULL, 0, NULL, um_lines[0], &cap);
        um_end(began);
        kept_seeded = um_keep(m, &after_seeded);
    }

    /* No file beforehand: none afterwards. */
    const int removed = littlefs_remove(m, UM_FILE);
    int kept_absent = -1;
    struct lfs_mount *began2 = um_begin();
    if (began2) {
        um_end(began2);
        kept_absent = um_keep(m, &after_absent);
    }

    const bool real_back = um_put_back(m, &real);
    const bool same = after_seeded.len == (int)(sizeof(accounts) - 1u) &&
                      memcmp(after_seeded.data, accounts, sizeof(accounts) - 1u) == 0;
    const int absent_len = after_absent.len;
    memset(real.data, 0, sizeof(real.data));    /* a board's real hashes */

    TEST_ASSERT_TRUE_MESSAGE(real_back, "the password file found here was not put back");
    TEST_ASSERT_EQUAL_INT(0, seeded);
    TEST_ASSERT_TRUE(began != NULL);
    TEST_ASSERT_TRUE_MESSAGE(changed_rc == PASSWD_OK,
                             "the test in between did not change the file");
    TEST_ASSERT_EQUAL_INT(0, kept_seeded);
    TEST_ASSERT_TRUE_MESSAGE(same, "the accounts present before the test are gone or changed");
    TEST_ASSERT_TRUE(removed == 0 || removed == LFS_ERR_NOENT);
    TEST_ASSERT_TRUE(began2 != NULL);
    TEST_ASSERT_EQUAL_INT(0, kept_absent);
    TEST_ASSERT_TRUE_MESSAGE(absent_len == -1, "a password file was left behind");
}

#if defined(ENABLE_BOOT_TESTS)
/* A client's connection slot survives the fixtures of this file. `ktest`
 * can run these tests while sshd serves clients; sw_start() began with
 * sshd_test_release_all_slots(), which cleared `in_use` on every slot, a
 * live client's included, and then took the first free one: the client's.
 * The slot here is taken as the listener takes one (in use, not
 * test-owned) and holds bytes the client sent. */
static void test_session_fixture_leaves_client_slot(void)
{
    static const uint8_t sent[] = "bytes a client sent";
    uint8_t got[sizeof(sent)];
    void *client = sshd_test_take_client_slot();
    if (client == NULL) {
        TEST_IGNORE_MESSAGE("every sshd slot is in use; none to stand in for a client");
    }
    const size_t pushed = sshd_test_ring_push(client, sent, sizeof(sent));

    sshd_test_release_all_slots();
    const bool after_reset = sshd_test_slot_in_use(client);
    /* The fixture the SSH-session refusal tests run. */
    sw.command = NULL;
    const bool started = sw_start(1u << 20, false, false);
    const bool own_slot = started && sw.slot != client;
    bool ended = false;
    if (started) {
        ended = sw_done_within(2000u);
        sw_finish();
    }
    const bool after_fixture = sshd_test_slot_in_use(client);
    memset(got, 0, sizeof(got));
    const size_t popped = sshd_test_ring_pop(client, got, sizeof(got));
    const bool bytes_same = popped == sizeof(sent) && memcmp(got, sent, sizeof(sent)) == 0;
    sshd_test_release_slot(client);

    TEST_ASSERT_EQUAL_UINT32(sizeof(sent), pushed);
    TEST_ASSERT_TRUE_MESSAGE(after_reset, "the slot reset freed a client's slot");
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE(ended);
    TEST_ASSERT_TRUE_MESSAGE(own_slot, "the fixture took the client's slot for itself");
    TEST_ASSERT_TRUE_MESSAGE(after_fixture, "the client's slot was freed by the fixture");
    TEST_ASSERT_TRUE_MESSAGE(bytes_same, "the client's received bytes were lost");
}
#endif

int test_suite_sshd(void)
{
    UnityBegin("sshd (public API + RX ring)");

    RUN_TEST(test_initial_stats_are_stopped);
    RUN_TEST(test_get_stats_tolerates_null);
    RUN_TEST(test_session_io_closed_when_peer_gone);
    RUN_TEST(test_session_write_ends_when_send_fails);
    RUN_TEST(test_session_write_ends_when_peer_gone);
    RUN_TEST(test_session_write_waits_for_live_client);
    RUN_TEST(test_session_write_limit_frees_lock);
    RUN_TEST(test_session_write_limit_needs_waiter);
    RUN_TEST(test_session_without_lock_outlives_limit);
    RUN_TEST(test_session_outlives_wait_for_other_holder);
    RUN_TEST(test_session_write_limit_counts_from_progress);
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_session_prompt_ends_when_client_stalls);
    RUN_TEST(test_session_prompt_goes_on_while_client_reads);
    RUN_TEST(test_session_prompt_goes_on_for_slow_client);
    RUN_TEST(test_session_prompt_silence_does_not_count);
    RUN_TEST(test_session_prompt_refused_outlives_limit);
#endif
    RUN_TEST(test_ring_push_pop_roundtrip);
    RUN_TEST(test_ring_push_to_full_caps_at_capacity);
    RUN_TEST(test_ring_partial_push_returns_pushed_count);
    RUN_TEST(test_ring_wraps_around);
    RUN_TEST(test_slot_pool_respects_max_sessions);
    RUN_TEST(test_preauth_deadline);
    RUN_TEST(test_sshd_status_writes_to_session);
    RUN_TEST(test_sshd_fingerprint_writes_to_session);
    RUN_TEST(test_adduser_writes_to_session);
    RUN_TEST(test_user_mgmt_refused_in_network_session);
    RUN_TEST(test_user_mgmt_refused_in_ssh_session);
    RUN_TEST(test_user_mgmt_refused_in_ssh_session_under_shell_lock);
    RUN_TEST(test_user_mgmt_refused_for_task_without_session);
    RUN_TEST(test_user_mgmt_runs_on_console);
    RUN_TEST(test_user_mgmt_runs_on_live_console_binding);
    RUN_TEST(test_user_mgmt_bad_names_refused);
    RUN_TEST(test_user_mgmt_fixture_puts_password_file_back);
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_session_fixture_leaves_client_slot);
#endif

    return UnityEnd();
}
