/*
 * test_session_end.c - how a remote shell session ends (#1802, #1578, #1427)
 *
 * A session belongs to its task. The task gives back the session slot, the
 * connection, open transfer files and the Lua state at its end; if it is
 * killed, the watch on it and the release task (session_reap.h) do. And
 * `sshd stop` only asks a session to end.
 *
 *   - test_telnet_kill_*: a client connects to telnetd over loopback, brings
 *     the session into a state (at the prompt, a framed upload, xput-bin,
 *     xget-bin to a client that stops reading, a Lua REPL, a running script)
 *     and the shell's `kill` ends the task. Each runs for more rounds than
 *     there are LittleFS handles (4) or sessions, so a round that leaks makes
 *     a later one fail, and compares the counts at the end;
 *   - test_reap_survives_forced_kill: a release whose own task is killed by
 *     force is done again;
 *   - test_reap_without_cleanup: a dead task is noticed although its cleanup
 *     callback is lost or its slot is never reclaimed, and a late callback does
 *     not reach the node's next task;
 *   - test_ssh_kill: the same as for telnet, for the daemon's own session task;
 *   - test_ssh_kill_inside_wolfssh: a session stopped by force there gives its
 *     library memory back;
 *   - test_ssh_connection_ends: a client connects to sshd over loopback;
 *     `sshd stop` or a kill of the session's task gives the slot back and
 *     resets the client's connection;
 *   - test_ssh_stop_leaves_session_to_its_task: right after sshd_stop() the
 *     session's wolfSSH object and slot are still there, and the slot is not
 *     given to a new connection;
 *   - test_ssh_hostkey_change_keeps_live_ctx: the wolfSSH context that a live
 *     session was made from outlives sshd_invalidate_hostkey();
 *   - test_ssh_hostkey_change_closes_listener: no listener without a context;
 *   - test_ssh_start_drops_a_changed_key: a start whose host key is replaced
 *     while it runs does not serve the old one;
 *   - test_ssh_stop_cuts_killed_session: `sshd stop` also cuts the connection
 *     of a killed session that is not released yet.
 */

#include "unity.h"
#include "test_harness.h"
#include "test_net_skip.h"
#include "test_wait.h"

#if defined(ENABLE_NETWORKING) && defined(ENABLE_BOOT_TESTS)

#include "../include/lua_slm.h"
#include "../include/net.h"
#include "../include/sched.h"
#include "../include/session_reap.h"
#include "../include/shell.h"
#include "../include/shell_io_tcp.h"
#include "../include/shell_session.h"
#include "../include/spinlock.h"
#include "../include/string.h"
#include "../include/task.h"
#include "../include/tcp_shell_server.h"
#include "../include/uart.h"
#include "arch/sys_arch.h"
#include "lwip/priv/tcp_priv.h"  /* tcp_active_pcbs */
#include "lwip/tcp.h"
#include "shell_internal.h"
#if defined(NET_SSHD)
#include "../net/ssh/sshd.h"
#include "../net/ssh/sshd_test.h"
#include "../net/ssh/wolf_heap.h"
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SE_PORT     2331u
#define SE_SSH_PORT 2332u
#define SE_ROUNDS   6u      /* > LFS_SLM_MAX_FILES and > SSHD_MAX_SESSIONS */
#define SE_FILE     "/mnt/files/se_file"
/* More than both TCP windows hold, so that xget-bin waits for the client. */
#define SE_GET_SIZE ((uint32_t)TCP_WND + (uint32_t)TCP_SND_BUF + 32768u)

#define SE_ASSERT_SAME(want, got, msg)  TEST_ASSERT_TRUE_MESSAGE((want) == (got), msg)

/* ---------- Counts ---------- */

struct se_usage {
    struct lua_slm_usage lua;
    int      watches;
    uint32_t sessions;
    uint32_t tcp_ctxs;
};

static lua_State *se_guard;     /* keeps the Lua heap from being reset */

static void se_measure(struct se_usage *u)
{
    lua_slm_usage_for_test(&u->lua);
    u->watches = lua_slm_session_watches_for_test();
    u->sessions = shell_session_pool_in_use();
    u->tcp_ctxs = shell_io_tcp_active_count();
}

/* The conditions sleep: a session's task has idle priority and shares CPU 0
 * with the test task. */
static void se_step(void)
{
    net_poll();
    task_sleep_ms(2);
}

static bool se_is_back(void *ctx)
{
    const struct se_usage *b = ctx;
    struct se_usage n;
    se_step();
    se_measure(&n);
    return n.sessions == b->sessions && n.tcp_ctxs == b->tcp_ctxs &&
           n.watches == b->watches &&
           n.lua.state_slots == b->lua.state_slots &&
           n.lua.states == b->lua.states &&
           n.lua.msg_subs == b->lua.msg_subs &&
           n.lua.router_subs == b->lua.router_subs &&
           n.lua.heap_bytes == b->lua.heap_bytes;
}

static struct task *se_find_task(const char *prefix)
{
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *t = task_slot(i);
        if (t && t->id != 0 && t->state != TASK_TERMINATED &&
            strncmp(t->name, prefix, strlen(prefix)) == 0) {
            return t;
        }
    }
    return NULL;
}

/* The shell's `kill` on the one task whose name starts with `prefix`, with its
 * wait in ms if not NULL. A task that holds a pi_mutex just then is refused,
 * so try for a while. */
static bool se_kill_wait(const char *prefix, const char *wait_ms)
{
    for (int i = 0; i < 100; i++) {
        const struct task *t = se_find_task(prefix);
        if (!t) {
            return false;
        }
        char num[12];
        (void)uart_snprintf(num, sizeof(num), "%u", t->id);
        char verb[] = "kill";
        char wait[12];
        (void)uart_snprintf(wait, sizeof(wait), "%s", wait_ms ? wait_ms : "");
        char *argv[] = { verb, num, wait, NULL };
        if (cmd_kill(wait_ms ? 3 : 2, argv) == 0) {
            return true;
        }
        se_step();
    }
    return false;
}

static bool se_kill(const char *prefix)
{
    return se_kill_wait(prefix, NULL);
}

/* ---------- The release task ---------- */

static struct se_reap {
    struct session_reap node;
    volatile uint32_t runs;
    volatile uint32_t done;
    volatile bool moved;
    volatile uint32_t cpu;
} se_reap;

/* The first run does not end by itself; the second finds itself on CPU 1. */
static void se_reap_release(struct session_reap *node)
{
    (void)node;
    const uint32_t run = ++se_reap.runs;
    for (uint32_t i = 0; run == 1 && i < 10000u; i++) {
        task_sleep_ms(1);
    }
    task_set_affinity(task_current(), 1);
    task_sleep_ms(2);
    se_reap.moved = cpu_id() == 1;
    irq_flags_t flags = session_reap_cpu0_irqsave();
    se_reap.cpu = cpu_id();
    se_reap.done++;
    session_reap_done();
    irq_restore(flags);
}

static bool se_reap_started(void *ctx)
{
    (void)ctx;
    session_reap_poll();
    task_sleep_ms(2);
    return se_reap.runs > 0u;
}

static bool se_reap_finished(void *ctx)
{
    (void)ctx;
    session_reap_poll();
    task_sleep_ms(2);
    return se_reap.done > 0u;
}

static void test_reap_survives_forced_kill(void)
{
    se_reap.runs = 0;
    se_reap.done = 0;
    se_reap.node.release = se_reap_release;
    session_reap_post(&se_reap.node);
    const bool started = test_wait_until("release task", se_reap_started, NULL,
                                         TEST_WAIT_S(5)) >= 0;
    const bool killed = started && se_kill_wait("sess-reap", "1");
    const bool finished = test_wait_until("second release", se_reap_finished, NULL,
                                          TEST_WAIT_S(5)) >= 0;
    uart_printf("  session-end reap: started=%d killed=%d finished=%d runs=%u "
                "moved=%d cpu=%u\n", started, killed, finished, se_reap.runs,
                se_reap.moved, se_reap.cpu);
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_TRUE(killed);
    TEST_ASSERT_TRUE_MESSAGE(finished,
        "a kill of the release task lost what it was releasing (#1802)");
    TEST_ASSERT_EQUAL_UINT32(2, se_reap.runs);
    TEST_ASSERT_TRUE(se_reap.moved);
    SE_ASSERT_SAME(0u, se_reap.cpu, "a release would call lwIP off CPU 0");
}

static struct se_watch {
    struct session_reap node;
    volatile uint32_t gone;
} se_watch;

static void se_watched_gone(struct session_reap *node)
{
    (void)node;
    se_watch.gone++;
}

static bool se_watch_gone(void *ctx)
{
    (void)ctx;
    session_reap_poll();
    task_sleep_ms(2);
    return se_watch.gone > 0u;
}

static void se_sleeper(void *arg)
{
    (void)arg;
    for (;;) {
        task_sleep_ms(10);
    }
}

static struct task *se_watched_task(void)
{
    se_watch.gone = 0;
    struct task *t = task_create_with_priority("se-watched", se_sleeper, NULL,
                                               TASK_PRIORITY_NORMAL);
    if (t != NULL) {
        session_reap_watch(&se_watch.node, t, se_watched_gone);
        task_set_affinity(t, 0);
        scheduler_add_task(t);
    }
    return t;
}

static void test_reap_without_cleanup(void)
{
    /* Whoever ran the callback was killed before it began. */
    struct task *t = se_watched_task();
    TEST_ASSERT_NOT_NULL(t);
    const task_cleanup_t callback = t->cleanup;
    void *const arg = t->cleanup_arg;
    task_set_cleanup(t, NULL, NULL);
    const bool killed = se_kill("se-watched");
    const bool lost = test_wait_until("lost callback", se_watch_gone, NULL,
                                      TEST_WAIT_S(5)) >= 0;
    uart_printf("  session-end watch: killed=%d lost=%d\n", killed, lost);
    TEST_ASSERT_TRUE(killed);
    /* Not later: the node would still be in use. */
    TEST_ASSERT_TRUE_MESSAGE(lost,
        "a session leaks if its task's cleanup callback is lost (#1802)");

    /* It was only late, and the node watches a new task by now. */
    t = se_watched_task();
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_NOT_NULL(callback);
    callback(arg);
    const uint32_t wrong = se_watch.gone;

    /* Ended, but nobody reclaims the slot. */
    const uint32_t generation = t->generation;
    scheduler_terminate_task(t);
    const bool kept = test_wait_until("unreclaimed task", se_watch_gone, NULL,
                                      TEST_WAIT_S(5)) >= 0;
    const bool reclaimed = t->generation != generation;
    uart_printf("  session-end watch: wrong=%u kept=%d reclaimed=%d\n", wrong,
                kept, reclaimed);
    SE_ASSERT_SAME(0u, wrong,
        "a late cleanup callback ended another session");
    TEST_ASSERT_TRUE_MESSAGE(kept,
        "a session leaks if nobody reclaims its task (#1802)");
    TEST_ASSERT_TRUE(reclaimed);
    TEST_ASSERT_EQUAL_UINT32(1, se_watch.gone);
}

/* ---------- A client on the loopback interface ---------- */

static struct se_client {
    struct tcp_pcb *pcb;        /* NULL once lwIP freed it */
    volatile bool connected;
    volatile bool ended;        /* by the server: a FIN or a reset */
    volatile bool reset;
    volatile bool hold;        /* takes no more: the window closes */
    volatile uint32_t total;    /* bytes that arrived */
    volatile size_t len;
    char out[1536];             /* start of what arrived, NUL as '.' */
} cl;

static err_t se_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    (void)pcb;
    cl.connected = err == ERR_OK;
    return ERR_OK;
}

static void se_err(void *arg, err_t err)
{
    (void)arg;
    cl.pcb = NULL;
    cl.reset = err == ERR_RST;
    cl.ended = true;
}

static err_t se_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    (void)err;
    if (p == NULL) {
        cl.ended = true;
        return ERR_OK;          /* se_close() frees the pcb */
    }
    for (const struct pbuf *q = p; q != NULL; q = q->next) {
        const char *data = q->payload;
        for (uint16_t i = 0; i < q->len && cl.len + 1 < sizeof(cl.out); i++) {
            cl.out[cl.len] = data[i] ? data[i] : '.';
            cl.len = cl.len + 1;
        }
    }
    cl.total = cl.total + p->tot_len;
    if (!cl.hold) {
        tcp_recved(pcb, p->tot_len);
    }
    pbuf_free(p);
    return ERR_OK;
}

static void se_close(void)
{
    sys_prot_t lev = lwip_core_lock();
    if (cl.pcb != NULL) {
        struct tcp_pcb *pcb = cl.pcb;
        cl.pcb = NULL;
        tcp_arg(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_abort(pcb);
    }
    lwip_core_unlock(lev);
}

static bool se_saw(void *want)
{
    se_step();
    return strstr(cl.out, want) != NULL;
}

/* Send `line` and wait for `want`, which must not be part of the echo. */
static bool se_say(const char *line, const char *want)
{
    memset(cl.out, 0, sizeof(cl.out));
    cl.len = 0;
    err_t e = ERR_CONN;
    sys_prot_t lev = lwip_core_lock();
    if (cl.pcb != NULL) {
        e = tcp_write(cl.pcb, line, (uint16_t)strlen(line), TCP_WRITE_FLAG_COPY);
        (void)tcp_output(cl.pcb);
    }
    lwip_core_unlock(lev);
    const bool ok = e == ERR_OK &&
        test_wait_until(want, se_saw, (void *)(uintptr_t)want, TEST_WAIT_S(10)) >= 0;
    if (!ok) {
        uart_printf("  session-end: sent %s got: %s\n", line, cl.out);
    }
    return ok;
}

/* Connect and wait for `want`. */
static bool se_open(uint16_t port, const char *want)
{
    se_close();
    memset(&cl, 0, sizeof(cl));
    ip_addr_t lo;
    IP_ADDR4(&lo, 127, 0, 0, 1);
    err_t e = ERR_MEM;
    sys_prot_t lev = lwip_core_lock();
    cl.pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (cl.pcb != NULL) {
        tcp_err(cl.pcb, se_err);
        tcp_recv(cl.pcb, se_recv);
        e = tcp_connect(cl.pcb, &lo, port, se_connected);
    }
    lwip_core_unlock(lev);
    return e == ERR_OK &&
           test_wait_until(want, se_saw, (void *)(uintptr_t)want, TEST_WAIT_S(10)) >= 0;
}

/* ---------- Telnet ---------- */

/* Room in the server's send buffer for its connection to the client. */
static uint32_t se_server_room(void)
{
    uint32_t room = TCP_SND_BUF;
    sys_prot_t lev = lwip_core_lock();
    for (struct tcp_pcb *p = tcp_active_pcbs; p != NULL; p = p->next) {
        if (cl.pcb != NULL && p->local_port == SE_PORT &&
            p->remote_port == cl.pcb->local_port) {
            room = p->snd_buf;      /* tcp_sndbuf() stops at 65535 */
        }
    }
    lwip_core_unlock(lev);
    return room;
}

struct se_stall {
    uint32_t room;
    uint32_t total;
    uint32_t same;      /* polls in a row that saw these two */
};

/* The server cannot send on: the client's window is full, and then its own
 * send buffer. What the session writes now stays in the session's ring. */
static bool se_stalled(void *ctx)
{
    struct se_stall *s = ctx;
    se_step();
    const uint32_t room = se_server_room();
    /* The buffer alone can look full while data still flows. */
    s->same = room == s->room && cl.total == s->total ? s->same + 1u : 0u;
    s->room = room;
    s->total = cl.total;
    return room < TCP_SND_BUF / 16u && s->same >= 50u;
}

static void se_telnet_end(void)
{
    se_close();
    tcp_shell_server_stop();
    shell_io_tcp_test_set_write_timeout_ms(0);
    if (se_guard) {
        lua_slm_close(se_guard);
        se_guard = NULL;
    }
}

static bool se_telnet_idle(void *ctx)
{
    (void)ctx;
    se_step();
    return shell_io_tcp_active_count() == 0;
}

/* SE_ROUNDS sessions that send `lines` in turn, each waited for, and are then
 * killed. */
static void se_telnet_kills(const char *name, const char *const lines[][2],
                            size_t n, bool hold_last)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    se_telnet_end();            /* left by a test that failed */
    TEST_ASSERT_TRUE_MESSAGE(se_find_task("shell-tcp") == NULL,
                             "a telnet session is open");
    /* Connections of the tests before are still closing: not in the baseline. */
    (void)test_wait_until("no telnet connection", se_telnet_idle, NULL, TEST_WAIT_S(10));
    TEST_ASSERT_EQUAL_INT(0, tcp_shell_server_start(SE_PORT));
    if (hold_last) {
        /* The kill must come before the blocked write gives up. */
        shell_io_tcp_test_set_write_timeout_ms(60000);
    }
    se_guard = lua_slm_newstate();
    TEST_ASSERT_NOT_NULL(se_guard);

    struct se_usage base;
    se_measure(&base);
    uint32_t ready = 0, killed = 0;
    for (uint32_t i = 0; i < SE_ROUNDS; i++) {
        bool ok = se_open(SE_PORT, "slmos>");
        for (size_t k = 0; ok && k < n; k++) {
            cl.hold = hold_last && k + 1 == n;
            ok = se_say(lines[k][0], lines[k][1]);
        }
        if (ok && hold_last) {
            struct se_stall st = { 0u, 0u, 0u };
            ok = test_wait_until("full send buffer", se_stalled, &st,
                                 TEST_WAIT_S(10)) >= 0;
            uart_printf("  session-end stall: arrived=%u room=%u\n",
                        st.total, st.room);
        }
        ready += ok ? 1u : 0u;
        killed += se_kill("shell-tcp") ? 1u : 0u;
    }
    /* Before se_close(): the last client is connected, and with `hold_last`
     * does not read. */
    const bool back = test_wait_until(name, se_is_back, &base, TEST_WAIT_S(10)) >= 0;
    se_close();
    struct se_usage now;
    se_measure(&now);
    uart_printf("  session-end %s: ready=%u killed=%u of %u, left: sessions=%d "
                "tcp=%d lua_states=%d subs=%d router=%d heap=%d watches=%d\n",
                name, ready, killed, SE_ROUNDS,
                (int)(now.sessions - base.sessions),
                (int)(now.tcp_ctxs - base.tcp_ctxs),
                (int)(now.lua.state_slots - base.lua.state_slots),
                (int)(now.lua.msg_subs - base.lua.msg_subs),
                (int)(now.lua.router_subs - base.lua.router_subs),
                (int)(now.lua.heap_bytes - base.lua.heap_bytes),
                now.watches - base.watches);
    se_telnet_end();
    SE_ASSERT_SAME(SE_ROUNDS, ready,
        "a session could not do what the killed ones did (#1802)");
    TEST_ASSERT_EQUAL_UINT32(SE_ROUNDS, killed);
    SE_ASSERT_SAME(base.sessions, now.sessions,
        "a killed session kept its slot (#1802)");
    SE_ASSERT_SAME(base.tcp_ctxs, now.tcp_ctxs,
        "a killed session kept its connection (#1802)");
    SE_ASSERT_SAME(base.lua.state_slots, now.lua.state_slots,
        "a killed session kept its Lua state (#1578)");
    TEST_ASSERT_TRUE_MESSAGE(back, "a killed session left something (#1578)");
}

static void test_telnet_kill_at_prompt(void)
{
    se_telnet_kills("prompt", NULL, 0, false);
}

static void test_telnet_kill_in_framed_upload(void)
{
    static const char *const lines[][2] = {
        { "xput begin " SE_FILE " 100\r", "XPUT ok begin" },
    };
    se_telnet_kills("xput", lines, 1, false);
    (void)shell_execute("rm " SE_FILE);
}

static void test_telnet_kill_in_xput_bin(void)
{
    static const char *const lines[][2] = {
        { "xput-bin " SE_FILE " 100\r", "XPUT-BIN ready" },
    };
    se_telnet_kills("xput-bin", lines, 1, false);
    (void)shell_execute("rm " SE_FILE ".xput-tmp");
}

static void test_telnet_kill_in_xget_bin(void)
{
    static const char *const lines[][2] = {
        { "xget-bin " SE_FILE "\r", "XGET-BIN ready" },
    };
    char cmd[64];
    (void)uart_snprintf(cmd, sizeof(cmd), "truncate " SE_FILE " %u",
                        (unsigned)SE_GET_SIZE);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("touch " SE_FILE));
    TEST_ASSERT_EQUAL_INT(0, shell_execute(cmd));
    se_telnet_kills("xget-bin", lines, 1, true);
    (void)shell_execute("rm " SE_FILE);
}

#if !defined(PLATFORM_X86_64)
static void test_telnet_kill_in_lua_repl(void)
{
    static const char *const lines[][2] = {
        { "lua\r", ">>>" },
        { "M = string.rep('m', 20000) h = slm.msg_subscribe('/se/a', print) "
          "print('k' .. 'q')\r", "kq" },
    };
    se_telnet_kills("lua-repl", lines, 2, false);
}

static void test_telnet_kill_in_lua_script(void)
{
    static const char *const lines[][2] = {
        { "lua\r", ">>>" },
        { "print('k' .. 'q') while true do slm.sleep(5) end\r", "kq" },
    };
    se_telnet_kills("lua-script", lines, 2, false);
}

/* lua-admin has a state of its own for the command, not the session's. It
 * holds the shell mutation lock, and so refuses a kill, except while it waits
 * for input. */
static void test_telnet_kill_in_lua_admin(void)
{
    static const char *const lines[][2] = {
        { "lua-admin -e \"print('k' .. 'q') slm.read_line()\"\r", "kq" },
    };
    se_telnet_kills("lua-admin", lines, 1, false);
}
#endif

/* ---------- SSH ---------- */

#if defined(NET_SSHD)

struct se_ssh_base {
    uint32_t sessions;
    uint32_t active;
    size_t   heap;
};

static uint32_t se_ssh_active(void)
{
    struct sshd_stats st;
    sshd_get_stats(&st);
    return st.active;
}

static void se_ssh_measure(struct se_ssh_base *b)
{
    b->sessions = shell_session_pool_in_use();
    b->active = se_ssh_active();
    b->heap = wolf_heap_used_for_test();
}

static bool se_ssh_is_back(void *ctx)
{
    const struct se_ssh_base *b = ctx;
    struct se_ssh_base n;
    se_step();
    se_ssh_measure(&n);
    return n.sessions == b->sessions && n.active == b->active && n.heap == b->heap;
}

static bool se_ssh_at_prompt(void *ctx)
{
    se_step();
    return sshd_test_prompts_seen() != *(const uint32_t *)ctx;
}

/* A session of the daemon's own task, waiting at its prompt; NULL if it does
 * not get there. */
static void *se_ssh_open(void)
{
    uint32_t before = sshd_test_prompts_seen();
    void *c = sshd_test_session_start();
    if (c != NULL &&
        test_wait_until("ssh prompt", se_ssh_at_prompt, &before,
                        TEST_WAIT_S(10)) < 0) {
        uart_printf("  session-end ssh: no prompt\n");
        return NULL;
    }
    task_sleep_ms(20);
    return c;
}

static bool se_ssh_is_free(void *c)
{
    se_step();
    return sshd_test_slot_state(c) == SSHD_TEST_FREE;
}

static bool se_ssh_idle(void *ctx)
{
    (void)ctx;
    se_step();
    return se_ssh_active() == 0;
}

static void se_ssh_reset(void)
{
    (void)sshd_stop();
    sshd_test_release_all_slots();
    /* A session of the test before may still be ending. */
    (void)test_wait_until("no ssh session", se_ssh_idle, NULL, TEST_WAIT_S(5));
    sshd_invalidate_hostkey();      /* no context left from another test */
}

static void test_ssh_kill(void)
{
    se_ssh_reset();
    struct se_ssh_base base;
    se_ssh_measure(&base);
    uint32_t opened = 0, killed = 0;
    for (uint32_t i = 0; i < SE_ROUNDS; i++) {
        void *c = se_ssh_open();
        opened += c != NULL ? 1u : 0u;
        if (c != NULL && se_kill("sshd-")) {
            killed++;
            (void)test_wait_until("killed ssh slot", se_ssh_is_free, c, TEST_WAIT_S(5));
        }
    }
    se_ssh_reset();                 /* the context of these sessions */
    const bool back = test_wait_until("ssh kills", se_ssh_is_back, &base,
                                      TEST_WAIT_S(5)) >= 0;
    struct se_ssh_base now;
    se_ssh_measure(&now);
    uart_printf("  session-end ssh-kill: opened=%u killed=%u of %u, left: "
                "sessions=%d active=%d heap=%d\n", opened, killed, SE_ROUNDS,
                (int)(now.sessions - base.sessions),
                (int)(now.active - base.active),
                (int)((long)now.heap - (long)base.heap));
    SE_ASSERT_SAME(SE_ROUNDS, opened,
        "killed sessions kept the slots (#1802)");
    TEST_ASSERT_EQUAL_UINT32(SE_ROUNDS, killed);
    SE_ASSERT_SAME(base.sessions, now.sessions,
        "a killed SSH session kept its shell session (#1802)");
    TEST_ASSERT_TRUE_MESSAGE(back, "a killed SSH session left something (#1802)");
}

static bool se_ssh_held(void *ctx)
{
    (void)ctx;
    se_step();
    return sshd_test_send_held();
}

static void test_ssh_kill_inside_wolfssh(void)
{
    se_ssh_reset();
    struct se_ssh_base base;
    se_ssh_measure(&base);
    sshd_test_hold_send(true);
    void *c = sshd_test_session_start();
    const bool inside = c != NULL &&
        test_wait_until("wolfSSH send", se_ssh_held, NULL, TEST_WAIT_S(10)) >= 0;
    /* Memory that is not the session's stays: it would be wiped. */
    uint8_t *other = wolf_heap_alloc(64);
    if (other != NULL) {
        memset(other, 0x5A, 64);
    }

    const bool killed = inside && se_kill_wait("sshd-", "1");
    sshd_test_hold_send(false);
    const bool freed = killed &&
        test_wait_until("ssh slot", se_ssh_is_free, c, TEST_WAIT_S(5)) >= 0;
    const bool intact = other != NULL && other[0] == 0x5A && other[63] == 0x5A;
    wolf_heap_free(other);
    se_ssh_reset();
    const bool back = test_wait_until("ssh kill inside wolfSSH", se_ssh_is_back, &base,
                                      TEST_WAIT_S(5)) >= 0;
    struct se_ssh_base now;
    se_ssh_measure(&now);
    uart_printf("  session-end ssh-inside: inside=%d killed=%d freed=%d intact=%d "
                "heap=%d\n", inside, killed, freed, intact,
                (int)((long)now.heap - (long)base.heap));
    TEST_ASSERT_TRUE(inside);
    TEST_ASSERT_TRUE(killed);
    TEST_ASSERT_TRUE(freed);
    TEST_ASSERT_TRUE(intact);
    TEST_ASSERT_TRUE_MESSAGE(back,
        "a session killed inside wolfSSH kept its memory (#1802)");
}

static bool se_ssh_ended(void *ctx)
{
    const struct se_ssh_base *b = ctx;
    se_step();
    return cl.ended && se_ssh_active() == b->active;
}

static void test_ssh_connection_ends(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    se_ssh_reset();
    struct se_ssh_base base;
    se_ssh_measure(&base);
    uint32_t opened = 0, ended = 0, reset = 0;
    /* Round 0 ends with `sshd stop`, the others with a kill. */
    for (uint32_t i = 0; i <= SE_ROUNDS; i++) {
        if (sshd_start(SE_SSH_PORT) != SSHD_OK || !se_open(SE_SSH_PORT, "SSH-2.0-")) {
            break;
        }
        opened++;
        const bool asked = i == 0 ? sshd_stop() == SSHD_OK : se_kill("sshd-");
        if (asked && test_wait_until("ssh connection end", se_ssh_ended, &base,
                                     TEST_WAIT_S(5)) >= 0) {
            ended++;
            reset += cl.reset ? 1u : 0u;
        }
    }
    se_close();
    se_ssh_reset();
    const bool back = test_wait_until("ssh connections", se_ssh_is_back, &base,
                                      TEST_WAIT_S(5)) >= 0;
    uart_printf("  session-end ssh-connection: opened=%u ended=%u reset=%u of %u "
                "back=%d\n", opened, ended, reset, SE_ROUNDS + 1u, back);
    TEST_ASSERT_EQUAL_UINT32(SE_ROUNDS + 1u, opened);
    SE_ASSERT_SAME(SE_ROUNDS + 1u, ended,
        "a stopped or killed SSH session kept its slot or connection (#1802, #1427)");
    SE_ASSERT_SAME(SE_ROUNDS + 1u, reset,
        "a connection was closed, not cut: it stays while its client does not "
        "read (#1802)");
    TEST_ASSERT_TRUE_MESSAGE(back, "an ended SSH session left something");
}

static void test_ssh_stop_leaves_session_to_its_task(void)
{
    se_ssh_reset();
    struct se_ssh_base base;
    se_ssh_measure(&base);
    void *c = se_ssh_open();
    TEST_ASSERT_NOT_NULL(c);
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_OPEN, sshd_test_slot_state(c));

    /* IRQs masked on the session's CPU: its task cannot run in between. */
    void *taken[SSHD_MAX_SESSIONS] = { NULL };
    bool reused = false;
    irq_flags_t flags = irq_save();
    (void)sshd_stop();
    const int state = sshd_test_slot_state(c);
    const bool has_ssh = sshd_test_slot_has_ssh(c);
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        taken[i] = sshd_test_take_slot();
        reused = reused || taken[i] == c;
    }
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        if (taken[i] != NULL && taken[i] != c) {
            sshd_test_release_slot(taken[i]);
        }
    }
    irq_restore(flags);

    const bool freed = test_wait_until("stopped ssh session", se_ssh_is_free, c,
                                       TEST_WAIT_S(10)) >= 0;
    se_ssh_reset();
    const bool back = test_wait_until("ssh stop", se_ssh_is_back, &base,
                                      TEST_WAIT_S(5)) >= 0;
    uart_printf("  session-end ssh-stop: state=%d ssh=%d reused=%d freed=%d "
                "back=%d\n", state, has_ssh, reused, freed, back);
    TEST_ASSERT_TRUE_MESSAGE(has_ssh,
        "sshd stop freed a session its task still uses (#1427)");
    TEST_ASSERT_FALSE_MESSAGE(reused,
        "sshd stop gave away the slot of a running session (#1427)");
    TEST_ASSERT_EQUAL_INT(SSHD_TEST_ENDING, state);
    TEST_ASSERT_TRUE_MESSAGE(freed, "the session did not end after sshd stop");
    TEST_ASSERT_TRUE(back);
}

static void test_ssh_hostkey_change_keeps_live_ctx(void)
{
    se_ssh_reset();
    struct se_ssh_base base;
    se_ssh_measure(&base);
    void *a = se_ssh_open();
    TEST_ASSERT_NOT_NULL(a);

    /* What `sshd regenerate-host-key` does with a session open. */
    irq_flags_t flags = irq_save();
    const size_t before = wolf_heap_used_for_test();
    (void)sshd_stop();
    sshd_invalidate_hostkey();
    const size_t after = wolf_heap_used_for_test();
    irq_restore(flags);

    /* A new session gets a context of its own. The end of the old session
     * frees the old context and leaves the new one alone. */
    void *b = sshd_test_session_start();
    const bool a_freed = test_wait_until("old ssh session", se_ssh_is_free, a,
                                         TEST_WAIT_S(10)) >= 0;
    task_sleep_ms(50);
    const bool b_open = b != NULL && b != a &&
                        sshd_test_slot_state(b) == SSHD_TEST_OPEN;
    se_ssh_reset();
    const bool back = test_wait_until("ssh host key", se_ssh_is_back, &base,
                                      TEST_WAIT_S(10)) >= 0;
    uart_printf("  session-end ssh-hostkey: freed_early=%d a_freed=%d b_open=%d "
                "back=%d\n", (int)((long)before - (long)after), a_freed, b_open,
                back);
    TEST_ASSERT_TRUE_MESSAGE(before == after,
        "the context of a live session was freed (#1427)");
    TEST_ASSERT_TRUE(a_freed);
    TEST_ASSERT_TRUE_MESSAGE(b_open, "the new session did not outlive the old one");
    TEST_ASSERT_TRUE_MESSAGE(back, "a context or session leaked (#1427)");
}

static void test_ssh_hostkey_change_closes_listener(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    se_ssh_reset();
    const int first = sshd_start(SE_SSH_PORT);
    /* As if that start had come between the stop and this in `sshd
     * regenerate-host-key`. */
    sshd_invalidate_hostkey();
    const bool listening = sshd_listening();
    const int again = sshd_start(SE_SSH_PORT);
    const bool serves = again == SSHD_OK && se_open(SE_SSH_PORT, "SSH-2.0-");
    se_close();
    se_ssh_reset();
    TEST_ASSERT_EQUAL_INT(SSHD_OK, first);
    TEST_ASSERT_FALSE_MESSAGE(listening, "sshd listens without a context (#1427)");
    TEST_ASSERT_TRUE(serves);
}

/* `sshd regenerate-host-key`, and a later start that got as far as the key. */
static void se_key_changes(void)
{
    sshd_invalidate_hostkey();
    (void)sshd_test_load_hostkey();
}

static void test_ssh_start_drops_a_changed_key(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    se_ssh_reset();
    sshd_test_before_publish(se_key_changes);
    const int rc = sshd_start(SE_SSH_PORT);
    sshd_test_before_publish(NULL);
    const bool listening = sshd_listening();
    const int again = sshd_start(SE_SSH_PORT);
    se_ssh_reset();
    TEST_ASSERT_FALSE_MESSAGE(rc == SSHD_OK || listening,
        "sshd started with a host key that had been replaced (#1427)");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, again);
}

/* The daemon's connections that are still open. */
static uint32_t se_ssh_pcbs(void)
{
    uint32_t n = 0;
    sys_prot_t lev = lwip_core_lock();
    for (const struct tcp_pcb *p = tcp_active_pcbs; p != NULL; p = p->next) {
        n += p->local_port == SE_SSH_PORT ? 1u : 0u;
    }
    lwip_core_unlock(lev);
    return n;
}

static void test_ssh_stop_cuts_killed_session(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    se_ssh_reset();
    struct se_ssh_base base;
    se_ssh_measure(&base);
    const bool open = sshd_start(SE_SSH_PORT) == SSHD_OK &&
                      se_open(SE_SSH_PORT, "SSH-2.0-");
    /* IRQs masked on CPU 0: the release task does not get in between. */
    uint32_t before = 0, after = 0;
    bool killed = false;
    for (int i = 0; i < 100 && open && !killed; i++) {
        struct task *t = se_find_task("sshd-");
        irq_flags_t flags = irq_save();
        killed = t != NULL && task_kill(t, t->generation) == TASK_KILL_OK;
        if (killed) {
            before = se_ssh_pcbs();
            (void)sshd_stop();
            after = se_ssh_pcbs();
        }
        irq_restore(flags);
        if (!killed) {
            se_step();
        }
    }
    const bool ended = killed && test_wait_until("killed and stopped ssh", se_ssh_ended,
                                                 &base, TEST_WAIT_S(5)) >= 0;
    se_close();
    se_ssh_reset();
    const bool back = test_wait_until("ssh kill and stop", se_ssh_is_back, &base,
                                      TEST_WAIT_S(5)) >= 0;
    uart_printf("  session-end ssh-kill-stop: open=%d killed=%d pcbs=%u,%u ended=%d "
                "back=%d\n", open, killed, before, after, ended, back);
    TEST_ASSERT_TRUE(killed);
    TEST_ASSERT_EQUAL_UINT32(1, before);
    SE_ASSERT_SAME(0u, after,
        "sshd stop left the connection of a killed session open (#1427)");
    TEST_ASSERT_TRUE(ended);
    TEST_ASSERT_TRUE(back);
}
#endif /* NET_SSHD */

int test_suite_session_end(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_reap_survives_forced_kill);
    RUN_TEST(test_reap_without_cleanup);
    RUN_TEST(test_telnet_kill_at_prompt);
    RUN_TEST(test_telnet_kill_in_framed_upload);
    RUN_TEST(test_telnet_kill_in_xput_bin);
    RUN_TEST(test_telnet_kill_in_xget_bin);
#if !defined(PLATFORM_X86_64)
    RUN_TEST(test_telnet_kill_in_lua_repl);
    RUN_TEST(test_telnet_kill_in_lua_script);
    RUN_TEST(test_telnet_kill_in_lua_admin);
#endif
    se_telnet_end();
#if defined(NET_SSHD)
    RUN_TEST(test_ssh_kill);
    RUN_TEST(test_ssh_kill_inside_wolfssh);
    RUN_TEST(test_ssh_connection_ends);
    RUN_TEST(test_ssh_stop_leaves_session_to_its_task);
    RUN_TEST(test_ssh_hostkey_change_keeps_live_ctx);
    RUN_TEST(test_ssh_hostkey_change_closes_listener);
    RUN_TEST(test_ssh_start_drops_a_changed_key);
    RUN_TEST(test_ssh_stop_cuts_killed_session);
#endif
    return UNITY_END();
}

#endif /* ENABLE_NETWORKING && ENABLE_BOOT_TESTS */
