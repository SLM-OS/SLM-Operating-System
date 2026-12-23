/*
 * test_telnetd_cmd.c - Regression tests for the `telnetd` shell
 * command dispatcher and the shell_io_tcp enumeration / kick APIs.
 *
 * The live-smoke workflow in QEMU exercises the positive paths (start
 * → nc → sessions → kick). These tests pin down the error paths +
 * empty-state invariants that a real-world run can miss:
 *
 *   - `telnetd` with no args returns -1 (usage)
 *   - unknown subcommand returns -1
 *   - stop/status/sessions on a stopped daemon return 0
 *   - kick with no id, bad id, or no-matching-id returns -1
 *   - tcpsh alias dispatches through the same handler
 *   - shell_io_tcp_foreach visits zero entries when pool is empty
 *   - shell_io_tcp_kick returns false when pool is empty
 *   - shell_io_tcp_kick passes over closed slots with the same id (#1668)
 *   - shell_io_tcp_active_count starts at 0 (and is 0 again after the
 *     kick tests, so they freed their slots)
 *
 * Tests run before any `telnetd start` is issued, so global state is
 * stable (listener off, pool idle). We never *start* the listener —
 * doing so would leak a listening pcb into subsequent suites.
 */

#include "unity.h"
#include "../include/shell.h"
#include "../include/shell_io_tcp.h"
#include "../include/shell_session.h"
#include "../include/tcp_shell_server.h"
#include "../include/net.h"          /* net_shell_init */

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* ============================================================================
 * cmd_telnetd subcommand dispatch
 * ============================================================================ */

static void test_telnetd_no_args_returns_error(void)
{
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("telnetd"));
}

static void test_telnetd_unknown_subcmd_returns_error(void)
{
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("telnetd nonsense"));
}

static void test_telnetd_status_when_stopped(void)
{
    /* When the listener hasn't been started, `status` prints
     * "not running" and returns 0. */
    TEST_ASSERT_FALSE(tcp_shell_server_running());
    TEST_ASSERT_EQUAL_INT(0, shell_execute("telnetd status"));
}

static void test_telnetd_stop_when_stopped_is_noop(void)
{
    TEST_ASSERT_FALSE(tcp_shell_server_running());
    /* stop on an already-stopped daemon is documented as a no-op
     * that returns success. */
    TEST_ASSERT_EQUAL_INT(0, shell_execute("telnetd stop"));
    TEST_ASSERT_FALSE(tcp_shell_server_running());
}

static void test_telnetd_sessions_when_stopped(void)
{
    TEST_ASSERT_FALSE(tcp_shell_server_running());
    TEST_ASSERT_EQUAL_INT(0, shell_execute("telnetd sessions"));
}

static void test_telnetd_kick_no_id_returns_error(void)
{
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("telnetd kick"));
}

static void test_telnetd_kick_invalid_id_returns_error(void)
{
    /* "abc" isn't a valid session id → parse error → -1. */
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("telnetd kick abc"));
}

static void test_telnetd_kick_nonexistent_id_returns_error(void)
{
    /* 999 isn't an active session → kick returns false → handler -1. */
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("telnetd kick 999"));
}

/* ============================================================================
 * tcpsh alias — same handler, different argv[0]
 * ============================================================================ */

static void test_tcpsh_alias_dispatches(void)
{
    /* The handler uses argv[0] for error/status prefix, so this
     * should produce "tcpsh: not running" but return 0 — the alias
     * path must land in cmd_telnetd. */
    TEST_ASSERT_EQUAL_INT(0, shell_execute("tcpsh status"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("tcpsh kick abc"));
    TEST_ASSERT_EQUAL_INT(-1, shell_execute("tcpsh bogus"));
}

/* ============================================================================
 * shell_io_tcp_foreach / shell_io_tcp_kick on empty pool
 * ============================================================================ */

static uint32_t visit_count;

static bool count_visitor(const struct tcp_session_info *info, void *c)
{
    (void)info;
    (void)c;
    visit_count++;
    return true;
}

static void test_foreach_empty_pool_visits_zero(void)
{
    visit_count = 0;
    shell_io_tcp_foreach(count_visitor, NULL);
    TEST_ASSERT_EQUAL_UINT32(0, visit_count);
}

static void test_foreach_null_visitor_is_noop(void)
{
    /* Must not crash. */
    shell_io_tcp_foreach(NULL, NULL);
}

static void test_kick_empty_pool_returns_false(void)
{
    TEST_ASSERT_FALSE(shell_io_tcp_kick(1));
    TEST_ASSERT_FALSE(shell_io_tcp_kick(0));
    TEST_ASSERT_FALSE(shell_io_tcp_kick(0xFFFFFFFF));
}

/* ============================================================================
 * Kick with a closed slot in the pool (#1668)
 *
 * A closed session keeps its pool slot and its id until the close has
 * settled, and the next session may get the same id meanwhile.
 * ============================================================================ */

/* Above MAX_TCP_SHELL_SESSIONS, so no real session has them. */
#define KICK_ID        1668u
#define KICK_OTHER_ID  1669u

/* Counts the open sessions with the id that `c` points to. */
static bool count_id_visitor(const struct tcp_session_info *info, void *c)
{
    if (info->session_id == *(const uint32_t *)c) {
        visit_count++;
    }
    return true;
}

static uint32_t open_sessions_with_id(uint32_t id)
{
    visit_count = 0;
    shell_io_tcp_foreach(count_id_visitor, &id);
    return visit_count;
}

/* Two slots with KICK_ID, one of them closed, and an open one with another
 * id. Every slot is freed before the first assert, because a failed assert
 * returns. */
static void check_kick_closes_the_open_slot(bool closed_slot_first)
{
    struct shell_io *first  = shell_io_tcp_test_open(KICK_ID);
    struct shell_io *second = shell_io_tcp_test_open(KICK_ID);
    struct shell_io *other  = shell_io_tcp_test_open(KICK_OTHER_ID);
    bool have_slots = first && second && other;
    bool in_pool_order = (uintptr_t)first < (uintptr_t)second;
    uint32_t open_before = 0;
    uint32_t open_after = 0;
    uint32_t others_after = 0;
    bool kicked = false;
    bool kicked_again = false;

    if (have_slots) {
        shell_io_tcp_test_close(closed_slot_first ? first : second);
        open_before = open_sessions_with_id(KICK_ID);
        kicked = shell_io_tcp_kick(KICK_ID);
        open_after = open_sessions_with_id(KICK_ID);
        others_after = open_sessions_with_id(KICK_OTHER_ID);
        kicked_again = shell_io_tcp_kick(KICK_ID);
    }
    if (first) {
        shell_io_tcp_test_free(first);
    }
    if (second) {
        shell_io_tcp_test_free(second);
    }
    if (other) {
        shell_io_tcp_test_free(other);
    }

    TEST_ASSERT_TRUE_MESSAGE(have_slots, "no free session slots");
    TEST_ASSERT_TRUE_MESSAGE(in_pool_order, "slots not taken in pool order");
    TEST_ASSERT_EQUAL_UINT32(1, open_before);
    TEST_ASSERT_TRUE_MESSAGE(kicked, "the kick did not find the open session");
    TEST_ASSERT_TRUE_MESSAGE(open_after == 0,
                             "kick reported success but left the session open (#1668)");
    TEST_ASSERT_EQUAL_UINT32(1, others_after);
    TEST_ASSERT_FALSE_MESSAGE(kicked_again,
                              "a second kick found a session that is closed");
}

static void test_kick_skips_closed_slot_before_open_one(void)
{
    check_kick_closes_the_open_slot(true);
}

static void test_kick_skips_closed_slot_after_open_one(void)
{
    check_kick_closes_the_open_slot(false);
}

static void test_kick_only_closed_slot_returns_false(void)
{
    struct shell_io *io = shell_io_tcp_test_open(KICK_ID);
    TEST_ASSERT_NOT_NULL(io);
    shell_io_tcp_test_close(io);
    bool kicked = shell_io_tcp_kick(KICK_ID);
    shell_io_tcp_test_free(io);
    TEST_ASSERT_FALSE_MESSAGE(kicked,
                              "kick reported success for a closed session (#1668)");
}

/* A new slot before shell_io_tcp_attach_session: open, but without an id.
 * It is the slot KICK_ID had last. */
static void test_kick_does_not_find_a_slot_without_an_id(void)
{
    struct shell_io *former = shell_io_tcp_test_open(KICK_ID);
    TEST_ASSERT_NOT_NULL(former);
    shell_io_tcp_test_free(former);

    struct shell_io *io = shell_io_tcp_test_open(TCP_SHELL_NO_SESSION_ID);
    TEST_ASSERT_NOT_NULL(io);
    struct shell_session *s = shell_session_alloc();
    bool by_former_id = shell_io_tcp_kick(KICK_ID);
    bool by_zero = shell_io_tcp_kick(0u);
    bool by_no_id = shell_io_tcp_kick(TCP_SHELL_NO_SESSION_ID);
    uint32_t listed = open_sessions_with_id(KICK_ID) + open_sessions_with_id(0u) +
                      open_sessions_with_id(TCP_SHELL_NO_SESSION_ID);
    uint32_t listed_attached = 0;
    bool by_own_id = false;
    if (s) {
        shell_io_tcp_attach_session(io, s);
        listed_attached = open_sessions_with_id(s->id);
        by_own_id = shell_io_tcp_kick(s->id);
        shell_io_tcp_attach_session(io, NULL);
        shell_session_free(s);
    }
    shell_io_tcp_test_free(io);

    TEST_ASSERT_TRUE_MESSAGE(io == former, "the test did not reuse the slot");
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_FALSE_MESSAGE(by_former_id,
                              "a kick of the slot's former id closed the new session");
    TEST_ASSERT_FALSE_MESSAGE(by_zero, "a kick of id 0 closed a session without an id");
    TEST_ASSERT_FALSE_MESSAGE(by_no_id,
                              "a kick of the no-session id closed a session without an id");
    TEST_ASSERT_EQUAL_UINT32(0, listed);
    TEST_ASSERT_EQUAL_UINT32(1, listed_attached);
    TEST_ASSERT_TRUE_MESSAGE(by_own_id, "a kick did not find the attached session");
}

static void test_active_count_starts_zero(void)
{
    /* Runs before any TCP session, so the pool is idle. */
    TEST_ASSERT_EQUAL_UINT32(0, shell_io_tcp_active_count());
}

static void test_output_normalization_preserves_split_crlf(void)
{
    char out[16];
    size_t n = shell_io_tcp_test_normalize_output("\r", "\n", out, sizeof(out));
    TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n);
    TEST_ASSERT_EQUAL_MEMORY("\r\n", out, 2);

    n = shell_io_tcp_test_normalize_output("a\n", NULL, out, sizeof(out));
    TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n);
    TEST_ASSERT_EQUAL_MEMORY("a\r\n", out, 3);

    n = shell_io_tcp_test_normalize_output("\n", NULL, out, 1);
    TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)n);

    n = shell_io_tcp_test_normalize_output("\n", NULL, out, 2);
    TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n);
    TEST_ASSERT_EQUAL_MEMORY("\r\n", out, 2);
}

/* ============================================================================
 * Entry
 * ============================================================================ */

int test_suite_telnetd_cmd(void)
{
    /* The test-kernel harness doesn't call shell_init, so net/telnetd
     * commands aren't normally registered at this point. Register them
     * ourselves so shell_execute can reach the cmd_telnetd handler.
     * Idempotent in practice — no other test suite calls this. */
    static bool registered = false;
    if (!registered) {
        net_shell_init();
        registered = true;
    }

    UNITY_BEGIN();

    /* cmd_telnetd subcommand dispatch */
    RUN_TEST(test_telnetd_no_args_returns_error);
    RUN_TEST(test_telnetd_unknown_subcmd_returns_error);
    RUN_TEST(test_telnetd_status_when_stopped);
    RUN_TEST(test_telnetd_stop_when_stopped_is_noop);
    RUN_TEST(test_telnetd_sessions_when_stopped);
    RUN_TEST(test_telnetd_kick_no_id_returns_error);
    RUN_TEST(test_telnetd_kick_invalid_id_returns_error);
    RUN_TEST(test_telnetd_kick_nonexistent_id_returns_error);

    /* tcpsh alias */
    RUN_TEST(test_tcpsh_alias_dispatches);

    /* shell_io_tcp internals on empty pool */
    RUN_TEST(test_foreach_empty_pool_visits_zero);
    RUN_TEST(test_foreach_null_visitor_is_noop);
    RUN_TEST(test_kick_empty_pool_returns_false);
    RUN_TEST(test_kick_skips_closed_slot_before_open_one);
    RUN_TEST(test_kick_skips_closed_slot_after_open_one);
    RUN_TEST(test_kick_only_closed_slot_returns_false);
    RUN_TEST(test_kick_does_not_find_a_slot_without_an_id);
    RUN_TEST(test_active_count_starts_zero);
    RUN_TEST(test_output_normalization_preserves_split_crlf);

    return UNITY_END();
}
