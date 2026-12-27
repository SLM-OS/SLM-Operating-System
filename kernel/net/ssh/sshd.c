/*
 * sshd.c - SSH daemon implementation.
 *
 * Listener pattern: lwIP raw API single accept pcb (mirrors
 * tcp_shell_server.c). Each accepted connection allocates a
 * `sshd_conn` slot with a per-connection RX ring buffer; a kernel
 * task is spawned to drive `wolfSSH_accept` to completion. On
 * success the connection is closed immediately — #199c is where the
 * shell channel gets bound to a `shell_session`.
 *
 * IO model:
 *
 *   - net_pump task (lwIP TX/RX) writes inbound bytes into the
 *     per-conn ring buffer from the `tcp_recv` callback under
 *     `conn->lock`. What does not fit waits in `conn->rx_pending`.
 *   - The session task calls `wolfSSH_accept`, which in turn calls
 *     our `wolf_io_recv` / `wolf_io_send` callbacks. `wolf_io_recv`
 *     refills the ring from `rx_pending` under the lwIP core lock,
 *     drains it and returns `WS_CBIO_ERR_WANT_READ`
 *     when empty (wolfSSH yield-loops on this); `wolf_io_send`
 *     `tcp_write` + `tcp_output` on the pcb.
 *
 * Host key:
 *
 *   - Ed25519 keypair persisted under
 *     `/mnt/files/etc/ssh/host_ed25519_key` — see
 *     kernel/net/ssh/host_key.c for the read/generate/persist flow.
 *   - `sshd_start` calls `host_key_load_or_generate` once, caches the
 *     [seed||pub] layout in `g_hostkey_raw`, and re-materialises a
 *     PKCS#8 DER form for `wolfSSH_CTX_UsePrivateKey_buffer` on each
 *     start (wolfSSH copies it internally). The cached buffer is
 *     wiped via `sshd_invalidate_hostkey` so the next start re-loads.
 */

#include "sshd.h"
#include "sshd_test.h"

#include "config.h"
#include "host_key.h"
#include "kill_defer.h"
#include "lua_slm.h"
#include "net.h"
#include "passwd.h"
#include "rng.h"
#include "sched.h"
#include "shell.h"
#include "shell_io.h"
#include "shell_io_ssh.h"
#include "shell_session.h"
#include "smp.h"
#include "spinlock.h"
#include "string.h"
#include "task.h"
#include "timer.h"
#include "uart.h"
#include "wolf_os.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lwip/tcp.h"
#include "lwip/pbuf.h"
#include "arch/sys_arch.h"  /* lwip_core_lock for task-context tcp_* calls */

#include <wolfssh/ssh.h>
#include <wolfssh/error.h>
#include <wolfssh/internal.h>
#include <wolfssh/log.h>
#include <wolfssl/wolfcrypt/asn_public.h>
#include <wolfssl/wolfcrypt/ed25519.h>
#include <wolfssl/wolfcrypt/random.h>

#define SSHD_RX_RING_BYTES   8192u

/* Pre-auth deadline (#1067): a connection must finish KEX and user
 * auth (both run inside wolfSSH_accept) within this many seconds or
 * the session task drops it. Without it the accept loop waits on
 * WS_WANT_READ forever, so SSHD_MAX_SESSIONS idle TCP connects hold
 * every slot. OpenSSH's LoginGraceTime defaults to 120 s. */
#define SSHD_PREAUTH_TIMEOUT_S   60u

/* TCP keepalive: silence from the client before the first probe. A client
 * that has closed answers a probe with a reset (Linux only once it has given
 * up on its unsent data, which can take 2 minutes). One whose network is gone
 * does not answer, and after lwIP's 9 probes, 75 s apart, the connection
 * ends: 735 s in all. Without it a client that is gone holds its slot for
 * ever if its FIN never arrives. That happens without a network, and also
 * with much input unread: while lwIP drops the segments that do not fit,
 * Linux repeats the first of them and never gets to its FIN (#1695). */
#define SSHD_KEEPALIVE_IDLE_MS   60000u

/* ---------------------------------------------------------------- */
/* Per-connection state                                              */
/* ---------------------------------------------------------------- */

struct sshd_conn {
    bool             in_use;
    struct tcp_pcb  *pcb;
    WOLFSSH         *ssh;

    /* RX ring buffer — filled by net_pump tcp_recv callback under
     * `lock`, drained by the session task's wolf_io_recv. */
    spinlock_t       lock;
    uint8_t          rx[SSHD_RX_RING_BYTES];
    uint16_t         rx_head;       /* write index */
    uint16_t         rx_tail;       /* read index */
    bool             peer_closed;   /* the receive stream is over: the
                                       client's FIN, or transport_lost */
    /* The TCP connection is gone for good, whatever is still in the ring or
     * in rx_pending: lwIP ended it (on_tcp_err: a reset, a keepalive that
     * got no answer, the abort `net restart` does to every connection), or
     * `sshd stop` closed it (conn_shutdown_locked). Unlike peer_closed
     * after a FIN, nothing can be sent any more either. Written under
     * `lock`, never cleared while the slot is in use. */
    bool             transport_lost;

    /* Received bytes that did not fit the ring yet (#1687), after every
     * byte in it. Owned by the slot; changed under the lwIP core lock. */
    struct pbuf     *rx_pending;

    /* Stats */
    uint32_t         session_id;

    /* The login (#1838), used by the session task only. in_preauth: the
     * task is in its pre-auth phase, with preauth_start the timer count at
     * which the phase began, the origin of the pre-auth deadline. phase:
     * where the login is (enum sshd_phase), for the console line of a
     * session that is ended. auth_not_checked: PASSWD_E_NOMEM or
     * PASSWD_E_BUSY of a password that was not checked although the session
     * itself had no reason to end; the session task then disconnects the
     * client instead of answering "wrong password". */
    bool             in_preauth;
    uint64_t         preauth_start;
    uint8_t          phase;
    int              auth_not_checked;

    /*
     * Ownership (#1838, #1427). A slot with a session task belongs to that
     * task from on_accept until the task itself closes it
     * (conn_close_locked): only the task frees `ssh` and gives the slot
     * back. `sshd stop` does not free anything a task may be using: it sets
     * `stopping` and closes the TCP side (conn_shutdown_locked), and the
     * task ends the session at its next look.
     *
     * The rule: everything a session holds is reachable from its slot until
     * it is released, and every release clears the slot's record of it in
     * the same interrupts-masked section (g_mod_lock) as the release
     * itself. A kill takes effect only when the task is switched out, which
     * cannot happen in such a section, so at whatever instant a session
     * task dies (a kill it could not handle itself, a forced stop), each
     * thing is either still recorded, and conns_reap_locked() and
     * sshd_orphans_release() release it, or released and not recorded.
     * Work that cannot run with interrupts masked (closing an upload file,
     * closing a Lua state) is done before the release, with the record
     * still in place, and is safe to do a second time. The table is in
     * docs/ssh.md ("What a session holds").
     *
     *   ssh         the wolfSSH object: wolfSSH_free in conn_close_locked
     *   pcb         the TCP connection: conn_drop_pcb_locked
     *   rx_pending  a received buffer not yet in the ring: the same
     *   pw_copy     the password being checked: wiped by the user-auth
     *               callback when the check returns, and by
     *               conn_close_locked
     *   ctx         the context `ssh` was made from, kept until the slot
     *               closes even if the host key is regenerated meanwhile:
     *               ctx_release_locked in conn_close_locked
     *   io, sess    the shell's I/O object and shell session of a logged-in
     *               session: recorded together by conn_shell_attach,
     *               released by conn_shell_detach; conns_reap_locked()
     *               moves them from a slot whose task is gone to g_orphans
     *   the slot    in_use: conn_close_locked
     * The session's place in the password queue is not recorded here: the
     * queue finds a place whose task is gone by itself (passwd.c).
     *
     * owner: the task's name for kill_defer_task_gone(); 0 for a slot
     * without a task (on_accept before the task exists, test slots).
     * authed: set by the task once its pre-auth phase is over. A slot whose
     * owner is gone without having closed it is closed by
     * conns_reap_locked().
     */
    uint64_t         owner;
    bool             stopping;      /* written under g_mod_lock, read atomically */
    bool             authed;
    WOLFSSH_CTX     *ctx;
    struct shell_io      *io;
    struct shell_session *sess;
    char             pw_copy[PASSWD_MAX_PASSWORD_LEN + 1u];
#if defined(ENABLE_BOOT_TESTS)
    struct sshd_test_login *test;   /* a test's pre-auth session */
#endif
};

/* ---------------------------------------------------------------- */
/* Module state                                                      */
/* ---------------------------------------------------------------- */

static DEFINE_SPINLOCK(g_mod_lock);
static struct tcp_pcb     *g_listen_pcb;
static uint16_t            g_listen_port;
static WOLFSSH_CTX        *g_ctx;
static struct sshd_conn    g_conns[SSHD_MAX_SESSIONS];

/* The counters below mutate under g_mod_lock. Reads (via
 * sshd_get_stats) are best-effort snapshots that don't lock; the
 * documented contract is that the values are advisory diagnostics, not
 * fenced observations. `volatile` keeps the compiler from CSE-ing the
 * unlocked reads across statements. */
static volatile uint32_t   g_accepted;
static volatile uint32_t   g_kex_completed;
static volatile uint32_t   g_kex_failed;
static volatile uint32_t   g_kex_timeouts;
static volatile uint32_t   g_active;
static volatile uint32_t   g_auth_not_checked;
static volatile uint32_t   g_sessions_cancelled;
static volatile uint32_t   g_sessions_reaped;
static volatile uint32_t   g_orphans_released;
static volatile int        g_last_kex_err;
static volatile uint32_t   g_last_kex_cpu;

/* ---------------------------------------------------------------- */
/* User authentication callback                                      */
/* ---------------------------------------------------------------- */

#include "passwd.h"

/*
 * Two user-auth callbacks live side-by-side, selected at compile time
 * by `NET_SSHD_DEMO_ALLOW_ALL`:
 *
 *   ON  → `sshd_userauth_allow_all` accepts every login; matches the
 *         #199c demo path. `sshd_autostart` prints a loud WARNING on
 *         every boot while this is wired.
 *
 *   OFF → `sshd_userauth_passwd` verifies (username, password) against
 *         `/mnt/files/etc/passwd` via the scrypt-based `passwd_verify`
 *         from #199d. Bootstrap gate: until `passwd_any_users()`
 *         returns true (operator has run `passwd <name> <pw>` on the
 *         console at least once), every auth attempt fails with the
 *         standard FAILURE response. Peer sees "Permission denied
 *         (password)." — uninformative to an attacker, operator
 *         diagnoses from the boot banner.
 *
 * Rate limiting + per-IP backoff are deferred to #199e. Public-key
 * auth is out of scope per #199's non-goals.
 *
 * The CMake default for `NET_SSHD_DEMO_ALLOW_ALL` flipped from ON to
 * OFF in this PR so real auth is the default once #199d landed; an
 * operator who wants the demo bypass can rebuild with
 * `-DNET_SSHD_DEMO_ALLOW_ALL=ON`.
 *
 * One scrypt derivation runs at a time (#1838, passwd.c), so the callback
 * sleeps in passwd_verify_until() until its turn. The limit it hands over
 * is the connection's own pre-auth deadline (the time the session task
 * started plus SSHD_PREAUTH_TIMEOUT_S), not a time counted from the call:
 * the password file read is inside it, a check never starts after it, and
 * a result that arrives after it is not used. The wait also ends when the
 * session must end for another reason (conn_end_reason: `sshd stop`, a
 * kill request, the connection lost or closed); the queue asks on every
 * look and once more with the turn taken.
 *
 * The callback asks conn_end_reason() before anything else, also before it
 * refuses a request it never queues (no users yet, another method than
 * password, a name or password of a length that cannot be right):
 * wolfSSH_accept handles one client message after another without
 * returning, so the session task's own look may be many requests away.
 *
 * A check that was not done (PASSWD_E_BUSY: no turn, or no result, before
 * the deadline; PASSWD_E_NOMEM: scrypt got no memory; PASSWD_E_CANCELLED)
 * is not answered with USERAUTH_FAILURE, which a client shows as a wrong
 * password: the callback returns WOULD_BLOCK, wolfSSH sends nothing and
 * wolfSSH_accept fails with WS_AUTH_PENDING, and the session task ends the
 * connection (sshd_session_end, or the "password not checked" branch of
 * sshd_session_preauth). An unknown user name is treated the same way at
 * each of these points (passwd.c unknown_user_in_turn). What differs is
 * time: an unknown name's turn is short, a known name's turn is one
 * derivation long, so with little time left before the deadline a known
 * name can get "no result before the deadline" (disconnect reason 12)
 * where an unknown one still gets the failure answer (docs/security.md).
 */

static_assert(PASSWD_KDF_WAIT_MS == SSHD_PREAUTH_TIMEOUT_S * 1000u,
              "adduser/passwd wait as long for their turn as a login may take");

/* What wolfSSH is told for a passwd_verify result. */
static int sshd_auth_result(int passwd_rc)
{
    if (passwd_rc == PASSWD_OK) return WOLFSSH_USERAUTH_SUCCESS;
    if (passwd_result_not_checked(passwd_rc)) return WOLFSSH_USERAUTH_WOULD_BLOCK;
    return WOLFSSH_USERAUTH_FAILURE;
}

/* The disconnect reason a client gets when its password was not checked.
 * wolfSSH's SendDisconnect carries no description text, so the reason
 * code is all the client sees (OpenSSH prints it: "Received disconnect
 * from <host> port <port>:12: "). */
static uint32_t sshd_auth_disconnect_reason(int passwd_rc)
{
    if (passwd_rc == PASSWD_E_NOMEM) {
        return (uint32_t)WOLFSSH_DISCONNECT_SERVICE_NOT_AVAILABLE;  /* 7 */
    }
    if (passwd_rc == PASSWD_E_CANCELLED) {
        return (uint32_t)WOLFSSH_DISCONNECT_BY_APPLICATION;         /* 11 */
    }
    return (uint32_t)WOLFSSH_DISCONNECT_TOO_MANY_CONNECTIONS;       /* 12 */
}

#if defined(ENABLE_BOOT_TESTS)
/* Tests: the pre-auth limit of sessions started from now on, in ms; 0 is
 * the daemon's own. */
static uint32_t g_test_preauth_ms;
/* Tests: called by the task that releases a session's shell session and
 * I/O object, after the steps that can be repeated and before the release
 * itself (SSHD_TEST_AT_*, sshd_test.h). A test stops the task there. */
static void (*g_test_release_hook)(int where);
#endif

static uint32_t sshd_preauth_limit_ms(void)
{
#if defined(ENABLE_BOOT_TESTS)
    if (g_test_preauth_ms != 0u) return g_test_preauth_ms;
#endif
    return SSHD_PREAUTH_TIMEOUT_S * 1000u;
}

/* A limit of `ms` in timer counts. */
static uint64_t sshd_ms_to_ticks(uint64_t freq, uint64_t ms)
{
    return (freq / 1000u) * ms + ((freq % 1000u) * ms) / 1000u;
}

/* The pre-auth limit in timer counts. */
[[maybe_unused]] static uint64_t sshd_preauth_limit_ticks(uint64_t freq)
{
    return sshd_ms_to_ticks(freq, sshd_preauth_limit_ms());
}

/* True once `limit_ms` of counter time have passed since `start`. A zero
 * `freq` (counter frequency unknown) never expires, so a timer that isn't
 * up can't drop every connection immediately. Unsigned subtraction handles
 * counter wrap. */
static bool sshd_preauth_expired_ms(uint64_t start, uint64_t now,
                                    uint64_t freq, uint64_t limit_ms)
{
    if (freq == 0u) {
        return false;
    }
    return (now - start) >= sshd_ms_to_ticks(freq, limit_ms);
}

/* True once the connection's pre-auth deadline has passed. */
static bool conn_preauth_over(const struct sshd_conn *c)
{
    return sshd_preauth_expired_ms(c->preauth_start, timer_get_count(),
                                   timer_get_frequency(),
                                   sshd_preauth_limit_ms());
}

/* True once the session has been asked to end: `sshd stop`, or a kill of
 * its task that waits for the pre-auth section to end (kill_defer.h). */
[[maybe_unused]] static bool conn_asked_to_end(const struct sshd_conn *c)
{
    return __atomic_load_n(&c->stopping, __ATOMIC_ACQUIRE) ||
           kill_defer_requested();
}

/* True once the connection is of no use to a login: lwIP ended it or `sshd
 * stop` closed it (transport_lost), or the client closed its side
 * (peer_closed after a FIN). Bytes still in the ring or in rx_pending do
 * not change that: before login there is nobody to answer, and a session
 * that waits for its password check cannot read them anyway. (After login
 * the shell reads what was received before a FIN: rx_at_eof_locked.) */
static bool conn_transport_gone(struct sshd_conn *c)
{
    irq_flags_t flags = spin_lock_irqsave(&c->lock);
    bool gone = c->transport_lost || c->peer_closed;
    spin_unlock_irqrestore(&c->lock, flags);
    return gone;
}

/*
 * The one question "must this session end now, and why" (enum sshd_end,
 * sshd.h). Called by the session's own task only (kill_defer_requested()
 * is about the caller), wherever a login can be waiting or about to go on:
 * the top of the session task's loop, after every accept step, the top of
 * the user-auth callback, every look of the password queue
 * (sshd_auth_cancelled), the return from the password check, and the
 * receive hook (wolf_io_recv). The deadline is part of the answer only in
 * the pre-auth phase.
 *
 * Every reason stays true once it is: `stopping`, transport_lost and
 * peer_closed are never cleared on a slot in use, a kill request is not
 * withdrawn, and the deadline does not move. So two looks never disagree
 * about whether the session must end, and the earlier reason in the order
 * below wins when two hold.
 */
static enum sshd_end conn_end_reason(struct sshd_conn *c)
{
    if (__atomic_load_n(&c->stopping, __ATOMIC_ACQUIRE)) return SSHD_END_STOP;
    if (kill_defer_requested()) return SSHD_END_KILL;
    if (conn_transport_gone(c)) return SSHD_END_TRANSPORT;
    if (c->in_preauth && conn_preauth_over(c)) return SSHD_END_DEADLINE;
    return SSHD_END_NONE;
}

/* The password queue's question on each look, and with the turn taken:
 * a session that must end gives up its place without a derivation. The
 * deadline is not asked about here: the queue has it as the check's limit
 * (struct passwd_wait) and answers PASSWD_E_BUSY for it. */
[[maybe_unused]] static bool sshd_auth_cancelled(void *ctx)
{
    enum sshd_end why = conn_end_reason((struct sshd_conn *)ctx);
    return why != SSHD_END_NONE && why != SSHD_END_DEADLINE;
}

/* Whether the slot's copy of a password holds any byte of one. */
[[maybe_unused]] static bool conn_pw_copy_set(const struct sshd_conn *c)
{
    for (size_t i = 0; i < sizeof(c->pw_copy); i++) {
        if (c->pw_copy[i] != '\0') return true;
    }
    return false;
}

#if defined(NET_SSHD_DEMO_ALLOW_ALL) && NET_SSHD_DEMO_ALLOW_ALL
static int sshd_userauth_allow_all(uint8_t auth_type,
                                   WS_UserAuthData *data,
                                   void *ctx)
#else
static int sshd_userauth_passwd(uint8_t auth_type,
                                WS_UserAuthData *data,
                                void *ctx)
#endif
{
#if defined(NET_SSHD_DEMO_ALLOW_ALL) && NET_SSHD_DEMO_ALLOW_ALL
    (void)auth_type;
    (void)data;
    (void)ctx;
    return WOLFSSH_USERAUTH_SUCCESS;
#else
    /* The connection (wolfSSH_SetUserAuthCtx in conn_bind_ssh). */
    struct sshd_conn *c = (struct sshd_conn *)ctx;
    if (c == NULL) {
        /* No session to take the deadline from or to record the outcome
         * in. Not reached: conn_bind_ssh always sets the callback context. */
        return WOLFSSH_USERAUTH_REJECTED;
    }

    /* First of all, before any request is refused or queued: a session that
     * must end answers nothing more. WOULD_BLOCK makes wolfSSH_accept
     * return to the session task without a reply to the client, and the
     * task ends the session for the reason it finds (the reasons stay
     * true, conn_end_reason). */
    c->auth_not_checked = 0;
    if (conn_end_reason(c) != SSHD_END_NONE) {
        c->phase = SSHD_PHASE_AUTH_ENTRY;
        return WOLFSSH_USERAUTH_WOULD_BLOCK;
    }

    /* Requests that are refused without a password check. */
    c->phase = SSHD_PHASE_ANSWERED;
    if (!passwd_any_users()) {
        return WOLFSSH_USERAUTH_FAILURE;
    }
    if (auth_type != WOLFSSH_USERAUTH_PASSWORD || data == NULL) {
        return WOLFSSH_USERAUTH_FAILURE;
    }
    if (data->usernameSz == 0u || data->usernameSz > PASSWD_MAX_USERNAME_LEN) {
        return WOLFSSH_USERAUTH_FAILURE;
    }
    if (data->sf.password.passwordSz == 0u ||
        data->sf.password.passwordSz > PASSWD_MAX_PASSWORD_LEN) {
        return WOLFSSH_USERAUTH_FAILURE;
    }

    /* The copy of the password that is checked lives in the connection
     * slot, not on this task's stack: a task that is stopped by force while
     * it waits for its turn never returns here, and its stack goes back to
     * the page allocator as it is (#1500). The slot is wiped by whoever
     * closes it, the task or conns_reap_locked() (conn_close_locked). */
    char username[PASSWD_MAX_USERNAME_LEN + 1u];
    /* Lengths are already bounded by the early-return checks above. */
    memcpy(username, data->username, data->usernameSz);
    username[data->usernameSz] = '\0';
    memcpy(c->pw_copy, data->sf.password.password,
           data->sf.password.passwordSz);
    c->pw_copy[data->sf.password.passwordSz] = '\0';

    /* The login's own deadline, and the session's reasons to end. */
    struct passwd_wait w = {
        .start       = c->preauth_start,
        .limit_ticks = sshd_preauth_limit_ticks(timer_get_frequency()),
        .cancelled   = sshd_auth_cancelled,
        .ctx         = c,
    };
    c->phase = SSHD_PHASE_AUTH_CHECK;
    int rc = passwd_verify_until(username, c->pw_copy, &w);

    /* Wipe the plaintext password before returning. secure_zero is the
     * standard helper (kernel/include/string.h) — defeats dead-store-elim.
     * A stop, a kill request or a lost client during the wait comes back
     * through here too. */
    secure_zero(c->pw_copy, sizeof(c->pw_copy));
#if defined(ENABLE_BOOT_TESTS)
    if (c->test != NULL) {
        c->test->pw_copy_wiped = !conn_pw_copy_set(c);
        c->test->left_queue = (rc == PASSWD_E_CANCELLED);
    }
#endif

    /* Whether a derivation ran: not when the queue gave the check up
     * (PASSWD_E_CANCELLED), gave it no turn before the deadline
     * (PASSWD_E_BUSY) or scrypt got no memory (PASSWD_E_NOMEM). */
    bool derived = !passwd_result_not_checked(rc);

    /* A result that came after the session had to end, or after the
     * deadline (the derivation itself can take longer than what was left),
     * is not used: right, wrong or unknown user, the login is over. The
     * session task ends it for the reason it finds; only a password that
     * was not checked for want of memory or of a turn, on a session with
     * no other reason to end, is recorded for the "password not checked"
     * ending (auth_not_checked). */
    enum sshd_end why = conn_end_reason(c);
    if (why == SSHD_END_NONE && derived) {
        c->phase = (rc == PASSWD_OK) ? SSHD_PHASE_ACCEPTED
                                     : SSHD_PHASE_ANSWERED;
        return sshd_auth_result(rc);
    }
    if (why == SSHD_END_NONE) {
        c->auth_not_checked = rc;
    } else if (why == SSHD_END_DEADLINE) {
        /* The deadline passed while the password waited (the queue's own
         * PASSWD_E_BUSY) or while the derivation ran. */
        c->auth_not_checked = (rc == PASSWD_E_NOMEM) ? PASSWD_E_NOMEM
                                                     : PASSWD_E_BUSY;
    }
    c->phase = derived ? SSHD_PHASE_RESULT_UNUSED : SSHD_PHASE_NOT_CHECKED;
    return WOLFSSH_USERAUTH_WOULD_BLOCK;
#endif
}

/* ---------------------------------------------------------------- */
/* Host key — VFS-persisted via kernel/net/ssh/host_key.c            */
/* ---------------------------------------------------------------- */

/* Cached keypair held resident for the daemon's lifetime. Loaded
 * from `/mnt/files/etc/ssh/host_ed25519_key` (or generated +
 * persisted on first boot). Layout is [32-byte private seed][32-byte
 * public key] — matches wolfSSH's WOLFSSH_FORMAT_RAW expectation. */
static uint8_t  g_hostkey_raw[HOST_KEY_RAW_BUF_LEN];
static uint32_t g_hostkey_raw_len;

const uint8_t *sshd_internal_public_key(void)
{
    if (g_hostkey_raw_len == 0u) return NULL;
    return g_hostkey_raw + HOST_KEY_PRIV_LEN;
}

/* Free a context that is no longer the daemon's once no slot uses it.
 * g_mod_lock held. */
static void ctx_release_locked(WOLFSSH_CTX *ctx)
{
    if (ctx == NULL || ctx == g_ctx) return;
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        if (g_conns[i].in_use && g_conns[i].ctx == ctx) return;
    }
    wolfSSH_CTX_free(ctx);
}

void sshd_invalidate_hostkey(void)
{
    /* Wipe the cached private+public buffer so the next sshd_start
     * re-runs the load path. Also drops the cached CTX so its cached
     * PrivateKey goes with it: at once if no session was made from it,
     * else when the last of those sessions has closed (a session that
     * `sshd stop` asked to end still uses its wolfSSH object, and that
     * object uses the context, until its task has finished). */
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    secure_zero(g_hostkey_raw, sizeof(g_hostkey_raw));
    g_hostkey_raw_len = 0u;
    WOLFSSH_CTX *old = g_ctx;
    g_ctx = NULL;
    ctx_release_locked(old);
    spin_unlock_irqrestore(&g_mod_lock, flags);
}

/* ---------------------------------------------------------------- */
/* RX ring buffer helpers                                            */
/* ---------------------------------------------------------------- */

static uint16_t ring_used_locked(const struct sshd_conn *c)
{
    return (uint16_t)((c->rx_head - c->rx_tail) & (SSHD_RX_RING_BYTES - 1u));
}

static uint16_t ring_free_locked(const struct sshd_conn *c)
{
    /* One byte reserved to distinguish full from empty. */
    return (uint16_t)(SSHD_RX_RING_BYTES - 1u - ring_used_locked(c));
}

static size_t ring_push(struct sshd_conn *c, const uint8_t *src, size_t n)
{
    irq_flags_t flags = spin_lock_irqsave(&c->lock);
    size_t can = ring_free_locked(c);
    if (n > can) n = can;
    for (size_t i = 0; i < n; i++) {
        c->rx[c->rx_head] = src[i];
        c->rx_head = (uint16_t)((c->rx_head + 1u) & (SSHD_RX_RING_BYTES - 1u));
    }
    spin_unlock_irqrestore(&c->lock, flags);
    return n;
}

/* The peer has closed and every byte it sent has been read. */
static bool rx_at_eof_locked(const struct sshd_conn *c)
{
    return c->peer_closed && ring_used_locked(c) == 0u && c->rx_pending == NULL;
}

/* Move pending bytes into the ring as far as they fit, and give the
 * window back for those bytes only. Call with the lwIP core lock held. */
static void rx_refill(struct sshd_conn *c)
{
    size_t moved = 0;
    while (c->rx_pending != NULL) {
        struct pbuf *head = c->rx_pending;
        size_t n = ring_push(c, (const uint8_t *)head->payload, head->len);
        moved += n;
        if (n < head->len) {
            pbuf_remove_header(head, n);
            break;
        }
        c->rx_pending = head->next;
        head->next = NULL;      /* or pbuf_free would free the rest too */
        pbuf_free(head);
    }
    if (moved > 0 && c->pcb != NULL) {
        tcp_recved(c->pcb, (uint16_t)moved);    /* at most one ring */
    }
}

static size_t ring_pop(struct sshd_conn *c, uint8_t *dst, size_t n,
                      bool *out_peer_closed)
{
    irq_flags_t flags = spin_lock_irqsave(&c->lock);
    size_t avail = ring_used_locked(c);
    if (n > avail) n = avail;
    for (size_t i = 0; i < n; i++) {
        dst[i] = c->rx[c->rx_tail];
        c->rx_tail = (uint16_t)((c->rx_tail + 1u) & (SSHD_RX_RING_BYTES - 1u));
    }
    bool closed = rx_at_eof_locked(c);
    spin_unlock_irqrestore(&c->lock, flags);
    if (out_peer_closed) *out_peer_closed = closed;
    return n;
}

/* ---------------------------------------------------------------- */
/* wolfSSH IO callbacks                                              */
/* ---------------------------------------------------------------- */

static int wolf_io_recv(WOLFSSH *ssh, void *buf, uint32_t sz, void *ctx)
{
    (void)ssh;
    struct sshd_conn *c = (struct sshd_conn *)ctx;
    if (!c) return WS_CBIO_ERR_GENERAL;

    /* A session that must end before login reads nothing more, whatever is
     * buffered: wolfSSH_accept handles message after message without
     * returning (ignore and debug messages, requests the callback refuses),
     * and this is the one place every one of them passes. The error makes
     * it return to the session task, which ends the session for the reason
     * it finds. Called on the session's own task (conn_end_reason). */
    if (c->in_preauth && conn_end_reason(c) != SSHD_END_NONE) {
        return WS_CBIO_ERR_CONN_RST;
    }

    /* Before the pop: an empty ring then means nothing is pending either,
     * so WANT_READ never hides waiting bytes. */
    sys_prot_t lev = lwip_core_lock();
    rx_refill(c);
    lwip_core_unlock(lev);

    bool peer_closed = false;
    size_t n = ring_pop(c, (uint8_t *)buf, (size_t)sz, &peer_closed);
    if (n > 0) return (int)n;
    if (peer_closed) return WS_CBIO_ERR_CONN_RST;
    return WS_CBIO_ERR_WANT_READ;
}

static int wolf_io_send(WOLFSSH *ssh, void *buf, uint32_t sz, void *ctx)
{
    (void)ssh;
    struct sshd_conn *c = (struct sshd_conn *)ctx;
    if (!c || !c->pcb) return WS_CBIO_ERR_CONN_RST;

    /* Runs on the session task; a mid-tcp_write preemption would let
     * net_pump mutate the same pcb's unsent/unacked queues. Hold the
     * lwIP core lock across the tcp_* triplet only — wolfSSH's crypto
     * runs before/after this callback, outside the lock. The tcp_err
     * callback that NULLs c->pcb also runs under this lock (on
     * net_pump), so the pcb re-check is race-free. */
    sys_prot_t lev = lwip_core_lock();
    if (!c->pcb) {
        lwip_core_unlock(lev);
        return WS_CBIO_ERR_CONN_RST;
    }

    /* tcp_sndbuf reports the snd_buf headroom in the pcb. If it's
     * zero we ask wolfSSH to come back later. */
    uint16_t cap = tcp_sndbuf(c->pcb);
    if (cap == 0u) {
        lwip_core_unlock(lev);
        return WS_CBIO_ERR_WANT_WRITE;
    }

    uint16_t take = (sz < cap) ? (uint16_t)sz : cap;
    err_t e = tcp_write(c->pcb, buf, take, TCP_WRITE_FLAG_COPY);
    if (e == ERR_OK) {
        e = tcp_output(c->pcb);
    }
    lwip_core_unlock(lev);
    if (e != ERR_OK) return WS_CBIO_ERR_GENERAL;
    return (int)take;
}

/* ---------------------------------------------------------------- */
/* lwIP TCP callbacks                                                */
/* ---------------------------------------------------------------- */

/* Close the TCP side of a slot and mark the peer gone. The slot, its
 * wolfSSH object and its ring stay. g_mod_lock held (see conn_close_locked
 * for the lwIP lock). */
static void conn_drop_pcb_locked(struct sshd_conn *c)
{
    if (c->pcb) {
        tcp_recv(c->pcb, NULL);
        tcp_err(c->pcb, NULL);
        tcp_arg(c->pcb, NULL);
        tcp_close(c->pcb);
        c->pcb = NULL;
    }
    if (c->rx_pending) {
        pbuf_free(c->rx_pending);
        c->rx_pending = NULL;
    }
}

/*
 * Ask a slot's session task to end (`sshd stop`): nothing the task may be
 * using is freed here. The task sees `stopping` at its next look (the
 * accept loop, the wait for a password check's turn) or, in the shell, the
 * closed peer, and closes the slot itself. Until then the slot stays in
 * use, so a listener started again cannot hand it to a new connection.
 * g_mod_lock held.
 */
static void conn_shutdown_locked(struct sshd_conn *c)
{
    __atomic_store_n(&c->stopping, true, __ATOMIC_RELEASE);
    conn_drop_pcb_locked(c);
    irq_flags_t flags = spin_lock_irqsave(&c->lock);
    c->transport_lost = true;
    c->peer_closed = true;
    spin_unlock_irqrestore(&c->lock, flags);
}

static void conn_close_locked(struct sshd_conn *c)
{
    /* Idempotent: tolerate a double-call (a slot's task closing it, and
     * conns_reap_locked or a test's cleanup finding it afterwards).
     * Without
     * the early-return, g_active would decrement twice for a single
     * connection (the > 0 guard keeps the counter from underflowing
     * but the count still drifts low).
     *
     * Callers: the slot's own session task; on_accept before the task
     * exists; and, for a slot that has no task or whose task is gone,
     * sshd_stop and conns_reap_locked. Never another task's live session
     * (#1427): that goes through conn_shutdown_locked.
     *
     * lwIP core lock: every caller holds g_mod_lock via
     * spin_lock_irqsave, which masks IRQs on this (CPU-0-pinned)
     * task and therefore subsumes lwip_core_lock — the tcp_* calls
     * below are already serialised against net_pump. */
    if (!c->in_use) return;
    if (c->ssh) {
        wolfSSH_free(c->ssh);
        c->ssh = NULL;
    }
    conn_drop_pcb_locked(c);
    /* The password a task that is gone was waiting to have checked; wiped
     * already if the callback returned. */
    secure_zero(c->pw_copy, sizeof(c->pw_copy));
    c->in_preauth = false;
    c->in_use = false;
    c->owner  = 0u;
    c->authed = false;
    c->io     = NULL;       /* the task's, or an orphan by now */
    c->sess   = NULL;
#if defined(ENABLE_BOOT_TESTS)
    c->test   = NULL;
#endif
    WOLFSSH_CTX *ctx = c->ctx;
    c->ctx = NULL;
    ctx_release_locked(ctx);
    if (g_active > 0) g_active--;
}

/*
 * What a logged-in session whose task is gone left behind, taken from its
 * slot by conns_reap_locked() and released by sshd_orphans_release(): the
 * reaper runs under g_mod_lock, also in on_accept, where a shell session
 * (its open upload file) cannot be released. Under g_mod_lock.
 */
struct sshd_orphan {
    struct shell_io      *io;
    struct shell_session *sess;
    uint32_t              seq;      /* which entry: one number per entry made */
};
static struct sshd_orphan g_orphans[SSHD_MAX_SESSIONS];
static uint32_t           g_orphan_count;
static uint32_t           g_orphan_seq;
static uint64_t           g_orphans_releaser;   /* kill_defer_task_token() of
                                                   the task in
                                                   sshd_orphans_release(); 0:
                                                   none */

/*
 * Close the slots whose session task is gone without having closed them:
 * a task killed in a way it could not handle itself (before it first ran;
 * stopped by force after the kill's wait in its pre-auth phase; or killed
 * in the shell, where a kill is not deferred). Such a task never runs again
 * (kill_defer_task_gone), so nothing uses its wolfSSH object: the object is
 * freed, the TCP side closed and the slot given back. A logged-in session's
 * shell I/O object, which points at the wolfSSH object, and its shell
 * session go to g_orphans first; a slot stays as it is while that table has
 * no room. g_mod_lock held.
 */
static void conns_reap_locked(void)
{
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        struct sshd_conn *c = &g_conns[i];
        if (!c->in_use || c->owner == 0u ||
            !kill_defer_task_gone(c->owner)) {
            continue;
        }
        if (c->io != NULL || c->sess != NULL) {
            if (g_orphan_count == SSHD_MAX_SESSIONS) continue;
            g_orphans[g_orphan_count].io   = c->io;
            g_orphans[g_orphan_count].sess = c->sess;
            g_orphans[g_orphan_count].seq  = ++g_orphan_seq;
            g_orphan_count++;
        }
        conn_close_locked(c);
        g_sessions_reaped++;
    }
}

/*
 * Release what the reaper took from dead logged-in sessions. Task context,
 * no lock held (shell_session_abandon closes a file). Called where the
 * daemon runs in a task anyway: `sshd stop`, `sshd start`, `sshd status`,
 * and each new session's task before its login, so the shell session is
 * free again by the time a new login needs one.
 *
 * A Lua script the dead task ran may have left the I/O object registered
 * with net_poll's watch for closed sessions, which would read it after the
 * free: lua_slm_session_io_gone() ends that watch first. The dead task's
 * Lua state is not closed (shell_session_abandon, #1578).
 */
static void sshd_orphans_release(void)
{
    /*
     * The caller is a task that can be killed like any other (a shell that
     * runs `sshd status`, a new session's task), so the ownership rule at
     * struct sshd_conn holds here too: an entry stays in g_orphans until
     * what it names is released, and each release clears the entry's
     * pointer in the same g_mod_lock section. The steps before a release
     * (ending the Lua watch of the I/O object, closing the session's
     * upload file) cannot run with interrupts masked; they leave the entry
     * in place and are safe to repeat, so a caller killed in the middle
     * leaves an entry the next caller finishes.
     *
     * One task releases at a time (g_orphans_releaser): a second one would
     * repeat the first's steps on a shell session that the first has given
     * back and a new login has taken meanwhile. A caller that finds a live
     * releaser returns; one that finds a releaser that is gone (killed in
     * the middle) takes over.
     */
    const uint64_t me = kill_defer_task_token();
    for (;;) {
        irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
        const bool other = g_orphans_releaser != 0u &&
                           g_orphans_releaser != me &&
                           !kill_defer_task_gone(g_orphans_releaser);
        if (g_orphan_count == 0u || other) {
            if (!other) g_orphans_releaser = 0u;
            spin_unlock_irqrestore(&g_mod_lock, flags);
            return;
        }
        g_orphans_releaser = me;
        const size_t top = g_orphan_count - 1u;
        const uint32_t seq = g_orphans[top].seq;
        struct shell_io      *io   = g_orphans[top].io;
        struct shell_session *sess = g_orphans[top].sess;
        spin_unlock_irqrestore(&g_mod_lock, flags);

        lua_slm_session_io_gone(io);            /* repeatable */
        shell_session_close_abandoned(sess);    /* repeatable */
#if defined(ENABLE_BOOT_TESTS)
        if (g_test_release_hook != NULL) {
            g_test_release_hook(SSHD_TEST_AT_ORPHAN_RELEASE);
        }
#endif

        /* Still the entry looked at above (`seq`: not one that took its
         * place after another caller released it)? */
        flags = spin_lock_irqsave(&g_mod_lock);
        if (g_orphan_count == top + 1u && g_orphans[top].seq == seq) {
            shell_session_release(sess);
            g_orphans[top].sess = NULL;
            shell_io_ssh_destroy(io);
            g_orphans[top].io = NULL;
            g_orphan_count = (uint32_t)top;
            g_orphans_released++;
        }
        spin_unlock_irqrestore(&g_mod_lock, flags);
    }
}

/* Whether dead sessions' shell sessions still wait to be released. */
static bool sshd_orphans_pending(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    const bool pending = g_orphan_count != 0u;
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return pending;
}

static err_t on_tcp_recv(void *arg, struct tcp_pcb *pcb,
                         struct pbuf *p, err_t err)
{
    (void)pcb;
    struct sshd_conn *c = (struct sshd_conn *)arg;
    if (!c) {
        if (p) pbuf_free(p);
        return ERR_VAL;
    }
    if (err != ERR_OK || p == NULL) {
        /* Peer FIN or RX error → flag closed; the session task drains
         * what's already here and then sees CBIO_ERR_CONN_RST. */
        if (p) pbuf_free(p);
        irq_flags_t flags = spin_lock_irqsave(&c->lock);
        c->peer_closed = true;
        spin_unlock_irqrestore(&c->lock, flags);
        return ERR_OK;
    }

    /* Take the chain whatever its size and keep what does not fit:
     * after a lost segment lwIP hands over all it held out of order as
     * one chain, which can be larger than the whole ring, and it offers
     * a refused chain again unchanged (#1687).
     *
     * One chain at a time. While part of one waits, a further one is
     * refused: lwIP keeps it, with any FIN behind it, and offers it
     * again. What waits here, that refused chain and lwIP's out-of-order
     * queue together are at most one receive window of data. */
    rx_refill(c);
    if (c->rx_pending != NULL) {
        return ERR_MEM;     /* without pbuf_free: lwIP still owns p */
    }
    c->rx_pending = p;
    rx_refill(c);
    return ERR_OK;
}

static void on_tcp_err(void *arg, err_t err)
{
    (void)err;
    struct sshd_conn *c = (struct sshd_conn *)arg;
    if (!c) return;
    /* pcb has been freed by lwIP at this point. */
    irq_flags_t flags = spin_lock_irqsave(&c->lock);
    c->pcb = NULL;
    c->transport_lost = true;
    c->peer_closed = true;
    spin_unlock_irqrestore(&c->lock, flags);
}

/* Connect an accepted pcb to its slot. Call with the lwIP core lock held. */
static void conn_wire_pcb(struct sshd_conn *c, struct tcp_pcb *pcb)
{
    tcp_arg(pcb,  c);
    tcp_recv(pcb, on_tcp_recv);
    tcp_err(pcb,  on_tcp_err);
    ip_set_option(pcb, SOF_KEEPALIVE);
    pcb->keep_idle = SSHD_KEEPALIVE_IDLE_MS;
}

/* ---------------------------------------------------------------- */
/* Session task — drives wolfSSH_accept                              */
/* ---------------------------------------------------------------- */

/* The session task's deadline predicate with a limit in seconds (the
 * tests' form; conn_preauth_over is the task's). */
static bool sshd_preauth_expired(uint64_t start, uint64_t now,
                                 uint64_t freq, uint32_t limit_s)
{
    return sshd_preauth_expired_ms(start, now, freq,
                                   (uint64_t)limit_s * 1000u);
}

/* The shell's I/O on this connection; closed once the peer is (#1695). */
static struct shell_io *conn_io_create(struct sshd_conn *c)
{
    return shell_io_ssh_create(c->ssh, &c->peer_closed);
}

#if defined(ENABLE_BOOT_TESTS)
static int sshd_test_accept_step(struct sshd_conn *c);
static void sshd_test_login_done(struct sshd_test_login *l, bool authed);
#endif

/* One step of the SSH handshake and user authentication. */
static int sshd_accept_step(struct sshd_conn *c)
{
#if defined(ENABLE_BOOT_TESTS)
    if (c->test != NULL) return sshd_test_accept_step(c);
#endif
    return wolfSSH_accept(c->ssh);
}

/*
 * Send the client an SSH disconnect message with `reason`, as a best
 * effort: one attempt, no waiting. True if the whole message went to the
 * TCP layer. False if it did not: the TCP side is closed already (`sshd
 * stop` and `net restart` close it before the session task gets here), or
 * its send buffer is full. Even a message that went out can be lost on the
 * way, since the connection is closed right after it. The console line
 * comes after the attempt and says which of the two it was.
 */
static bool sshd_send_disconnect(struct sshd_conn *c, uint32_t reason)
{
    bool sent = (SendDisconnect(c->ssh, reason) == WS_SUCCESS);
#if defined(ENABLE_BOOT_TESTS)
    if (c->test != NULL) {
        c->test->disconnect_attempts++;
        if (sent) c->test->disconnects_sent++;
    }
#endif
    if (sent) {
        uart_printf("[SSHD] conn %u: disconnect message sent, reason %u\r\n",
                    (unsigned)c->session_id, (unsigned)reason);
    } else {
        uart_printf("[SSHD] conn %u: disconnect message (reason %u) not "
                    "sent: the connection is closed already, or takes no "
                    "data\r\n", (unsigned)c->session_id, (unsigned)reason);
    }
    return sent;
}

/* Where the login was, for the console line of a session that is ended. */
static const char *sshd_phase_text(uint8_t phase)
{
    switch ((enum sshd_phase)phase) {
    case SSHD_PHASE_KEX:
        return "during key exchange or before an authentication request";
    case SSHD_PHASE_AUTH_ENTRY:
        return "as an authentication request arrived; it was not answered";
    case SSHD_PHASE_AUTH_CHECK:
        return "in its password check";
    case SSHD_PHASE_NOT_CHECKED:
        return "with a password waiting to be checked; no check ran";
    case SSHD_PHASE_RESULT_UNUSED:
        return "during its password check; the result was not used";
    case SSHD_PHASE_ANSWERED:
        return "after an authentication request was refused, waiting for "
               "the next";
    case SSHD_PHASE_ACCEPTED:
        return "after its password was accepted, before the client opened "
               "its session";
    case SSHD_PHASE_DONE:
        return "as the login finished";
    }
    return "?";
}

/*
 * End a session that has not logged in, for `why` (never SSHD_END_NONE):
 * the one place where the reason picks the counter, the console line and
 * whether the client is told. `err` is wolfSSH's last error, for `sshd
 * status`. The caller closes the slot.
 *
 *   stop        cancelled             disconnect reason 11 tried; not sent,
 *                                     the stop has closed the TCP side
 *   kill        cancelled             disconnect reason 11 tried
 *   transport   kex_fail              nothing tried: nobody to tell
 *   deadline    kex_fail, timeouts    disconnect reason 12 tried
 *
 * A disconnect message is one attempt (sshd_send_disconnect).
 */
static void sshd_session_end(struct sshd_conn *c, enum sshd_end why, int err)
{
    const char *what = "?";
    uint32_t tell = 0u;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    switch (why) {
    case SSHD_END_STOP:
        g_sessions_cancelled++;
        what = "sshd stop";
        tell = (uint32_t)WOLFSSH_DISCONNECT_BY_APPLICATION;
        break;
    case SSHD_END_KILL:
        g_sessions_cancelled++;
        what = "its task was killed";
        tell = (uint32_t)WOLFSSH_DISCONNECT_BY_APPLICATION;
        break;
    case SSHD_END_TRANSPORT:
        g_kex_failed++;
        g_last_kex_err = err;
        g_last_kex_cpu = cpu_id();
        what = "the connection was lost or closed by the client";
        break;
    case SSHD_END_DEADLINE:
    case SSHD_END_NONE:
        g_kex_failed++;
        g_kex_timeouts++;
        g_last_kex_err = err;
        g_last_kex_cpu = cpu_id();
        what = "no login before its deadline";
        tell = (uint32_t)WOLFSSH_DISCONNECT_TOO_MANY_CONNECTIONS;
        break;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
#if defined(ENABLE_BOOT_TESTS)
    if (c->test != NULL) {
        c->test->end_reason = (int)why;
        c->test->end_phase  = (int)c->phase;
    }
#endif
    if (why == SSHD_END_DEADLINE) {
        uart_printf("[SSHD] conn %u: ended before login: %s of %u ms, %s\r\n",
                    (unsigned)c->session_id, what,
                    (unsigned)sshd_preauth_limit_ms(),
                    sshd_phase_text(c->phase));
    } else {
        uart_printf("[SSHD] conn %u: ended before login: %s, %s\r\n",
                    (unsigned)c->session_id, what, sshd_phase_text(c->phase));
    }
    if (tell != 0u) {
        (void)sshd_send_disconnect(c, tell);
    }
}

/*
 * The pre-auth phase: key exchange and user authentication, inside one
 * kill-deferred section (kill_defer.h). True: authenticated, the slot is
 * the caller's to run a shell on. False: the slot is closed and given back.
 *
 * The section is what gives a `kill` of the task a path that keeps the
 * connection's ownership: the kill becomes a request (SSHD_END_KILL of
 * conn_end_reason), the loop below and the wait for the password check's
 * turn see it within one 10 ms look, the plaintext password is wiped by
 * the callback's own return path, and the slot is closed here before
 * kill_defer_exit() ends the task. While the task's scrypt derivation runs
 * it holds the turn's pi_mutex, so a kill's forced stop after its wait is
 * refused and the request stays until the derivation has returned.
 *
 * How the phase ends. conn_end_reason() is asked at the top of every turn
 * of the loop (so after every sleep) and again right after every accept
 * step, before the step's result is looked at: a stop that closed the TCP
 * side while wolfSSH_accept ran makes it fail with a socket error, and
 * that is a stop, not a failed key exchange. In order:
 *   1. stop, kill request, connection lost or closed: sshd_session_end.
 *   2. the step reported the login done: the session is logged in, unless
 *      the deadline has passed (sshd_session_end, deadline).
 *   3. a password was not checked for want of memory or of a turn or
 *      result before the deadline: counted as pw_not_checked, disconnect
 *      reason 7 or 12.
 *   4. the deadline has passed: sshd_session_end.
 *   5. the step wants to read or write: sleep 10 ms, next turn.
 *   6. any other error: kex_fail, "wolfSSH_accept fatal".
 */
static bool sshd_session_preauth(struct sshd_conn *c)
{
    if (!kill_defer_enter()) {
        /* A kill is pending already: take nothing, give the slot back. */
        const unsigned id = (unsigned)c->session_id;
        irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
        g_sessions_cancelled++;
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, flags);
        uart_printf("[SSHD] conn %u: ended before login: its task was "
                    "killed, before the session began\r\n", id);
        return false;
    }

    /* Yield-loop on wolfSSH_accept until KEX + auth complete, a fatal
     * error, or a reason to end. timer_get_count() reads CNTPCT/TSC, so
     * the deadline holds even without timer IRQs. */
    bool kex_ok = false;
    int err = 0;
    c->phase = SSHD_PHASE_KEX;
    c->preauth_start = timer_get_count();
    c->in_preauth = true;
    for (;;) {
        enum sshd_end why = conn_end_reason(c);
        if (why != SSHD_END_NONE) {
            sshd_session_end(c, why, err);
            break;
        }
        int ret = sshd_accept_step(c);
        err = (ret == WS_SUCCESS) ? WS_SUCCESS : wolfSSH_get_error(c->ssh);
        if (ret == WS_SUCCESS) c->phase = SSHD_PHASE_DONE;
        why = conn_end_reason(c);
        if (why != SSHD_END_NONE && why != SSHD_END_DEADLINE) {
            sshd_session_end(c, why, err);
            break;
        }
        if (ret == WS_SUCCESS) {
            /* The deadline covers the whole of the phase: a login whose
             * last message came after it is dropped like one that never
             * finished. */
            if (why == SSHD_END_DEADLINE) {
                sshd_session_end(c, why, err);
                break;
            }
            irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
            g_kex_completed++;
            spin_unlock_irqrestore(&g_mod_lock, flags);
            kex_ok = true;
            break;
        }
        if (c->auth_not_checked != 0) {
            /* The password was not checked (#1838): no turn for the scrypt
             * derivation, or no result from it, in the time the login had
             * left, or no memory for it. Not a wrong password, so no
             * USERAUTH_FAILURE was sent (the callback answered WOULD_BLOCK):
             * tell the client with a disconnect. */
            int not_checked = c->auth_not_checked;
            uint32_t reason = sshd_auth_disconnect_reason(not_checked);
            irq_flags_t mflags = spin_lock_irqsave(&g_mod_lock);
            g_auth_not_checked++;
            spin_unlock_irqrestore(&g_mod_lock, mflags);
#if defined(ENABLE_BOOT_TESTS)
            if (c->test != NULL) {
                c->test->end_reason = (int)why;
                c->test->end_phase  = (int)c->phase;
            }
#endif
            uart_printf("[SSHD] conn %u: password not checked (%s), "
                        "ending the connection with disconnect reason %u; "
                        "not a wrong password\r\n",
                        (unsigned)c->session_id,
                        (not_checked == PASSWD_E_NOMEM)
                            ? "no memory for scrypt"
                            : (c->phase == SSHD_PHASE_RESULT_UNUSED)
                                ? "no result from the check before the "
                                  "login deadline"
                                : (why == SSHD_END_NONE)
                                    /* PASSWD_E_BUSY with time left: every
                                     * place in the queue was taken. */
                                    ? "no place in the queue for password "
                                      "checks"
                                    : "no turn for scrypt before the login "
                                      "deadline",
                        (unsigned)reason);
            (void)sshd_send_disconnect(c, reason);
            break;
        }
        if (why == SSHD_END_DEADLINE) {
            sshd_session_end(c, why, err);
            break;
        }
        if (err == WS_WANT_READ || err == WS_WANT_WRITE) {
            /* The top of the loop asks again after the sleep. */
            sleep_ms(10);
            continue;
        }
        /* Any other error is fatal. */
        irq_flags_t mflags = spin_lock_irqsave(&g_mod_lock);
        g_kex_failed++;
        g_last_kex_err = err;
        g_last_kex_cpu = cpu_id();
        spin_unlock_irqrestore(&g_mod_lock, mflags);
        uart_printf("[SSHD] conn %u: wolfSSH_accept fatal err=%d (%s)\r\n",
                    (unsigned)c->session_id,
                    err, wolfSSH_get_error_name(c->ssh));
        break;
    }

    /* The phase is over either way: the deadline and the receive hook's
     * look are for a session that has not logged in. */
    if (kex_ok) {
        c->in_preauth = false;
    } else {
        irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, flags);
    }
    /* Does not return if a kill was requested meanwhile. On the failure
     * path the slot is closed already. On the success path a kill that
     * arrived after the last look above ends the task here with the slot
     * still open and not yet `authed`: conns_reap_locked closes it. */
    kill_defer_exit();
    if (kex_ok) {
        c->authed = true;
    }
    return kex_ok;
}

#define CONN_SHELL_NO_SESSION   (-1)
#define CONN_SHELL_NO_IO        (-2)

/*
 * Give the logged-in session its shell session and shell I/O object, and
 * record both in the slot. All in one g_mod_lock section: a kill takes
 * effect only when the task is switched out, which cannot happen with
 * interrupts masked, so a killed task has either nothing or both recorded
 * where conns_reap_locked() finds them. 0, or CONN_SHELL_NO_*.
 */
static int conn_shell_attach(struct sshd_conn *c)
{
    int rc = 0;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    struct shell_session *sess = shell_session_alloc();
    struct shell_io *io = (sess != NULL) ? conn_io_create(c) : NULL;
    if (sess == NULL) {
        rc = CONN_SHELL_NO_SESSION;
    } else if (io == NULL) {
        /* A session just allocated holds nothing to close: give it back
         * here, where no kill can come between. */
        shell_session_release(sess);
        rc = CONN_SHELL_NO_IO;
    } else {
        sess->io = io;
        c->sess  = sess;
        c->io    = io;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
    if (rc == 0) {
        shell_session_bind(task_current(), sess);
    }
    return rc;
}

/*
 * The session's own release of what conn_shell_attach() gave it, by the
 * ownership rule at struct sshd_conn: both stay recorded in the slot while
 * the session's upload file and Lua state are closed (which can sleep), and
 * each is then given back in the same g_mod_lock section that clears its
 * record. A task killed before that section leaves both to the reaper
 * (conns_reap_locked, sshd_orphans_release, which close what was still
 * open); one killed after it has nothing of the two left.
 */
static void conn_shell_detach(struct sshd_conn *c)
{
    shell_session_unbind(task_current());
    shell_session_close(c->sess);
#if defined(ENABLE_BOOT_TESTS)
    if (g_test_release_hook != NULL) {
        g_test_release_hook(SSHD_TEST_AT_DETACH);
    }
#endif
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    shell_session_release(c->sess);
    c->sess = NULL;
    shell_io_ssh_destroy(c->io);
    c->io   = NULL;
    spin_unlock_irqrestore(&g_mod_lock, flags);
}

static void sshd_session_task(void *arg)
{
    struct sshd_conn *c = (struct sshd_conn *)arg;
    if (!c || !c->ssh) {
        task_exit();
        return;
    }
    /* What dead sessions left: free before this login needs a shell
     * session. */
    sshd_orphans_release();

#if defined(ENABLE_BOOT_TESTS)
    struct sshd_test_login *test = c->test;
#endif
    bool authed = sshd_session_preauth(c);
#if defined(ENABLE_BOOT_TESTS)
    if (test != NULL) {
        /* A test's session ends with its pre-auth phase: no shell. One
         * that asks for it first holds a shell session and I/O object as
         * a logged-in session does, until it is asked to end. */
        if (authed && test->hold_after_auth) {
            if (conn_shell_attach(c) == 0) {
                test->holding = true;
                while (!conn_asked_to_end(c)) {
                    task_sleep_ms(10);
                }
                conn_shell_detach(c);
                test->holding = false;
            }
        }
        if (authed) {
            irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
            conn_close_locked(c);
            spin_unlock_irqrestore(&g_mod_lock, flags);
        }
        sshd_test_login_done(test, authed);
        task_exit();
        return;
    }
#endif
    if (!authed) {
        task_exit();
        return;
    }

    /* KEX done — bind the wolfSSH stream to a shell_session and run
     * the normal REPL. The user-auth callback gate (wired in #199d)
     * gets driven from inside wolfSSH_accept above, so reaching here
     * means the peer has either authenticated successfully or
     * wolfSSH's default policy (refuse everything in the current
     * config) let nothing pass — for #199c we accept all auth so the
     * demo works; #199d adds the real check.
     *
     * #199e flips the default-on flip behind the bootstrap gate after
     * #199d. */
    int attached = conn_shell_attach(c);
    /* No shell session free, while dead sessions' ones still wait to be
     * released: sshd_orphans_release() returns at once when another task
     * is at it, so give that task a moment (1 s at most) and try again. */
    for (int tries = 0; attached == CONN_SHELL_NO_SESSION && tries < 100 &&
                        sshd_orphans_pending(); tries++) {
        sleep_ms(10);
        sshd_orphans_release();
        attached = conn_shell_attach(c);
    }
    if (attached != 0) {
        if (attached == CONN_SHELL_NO_SESSION) {
            const char *msg = "sshd: session pool exhausted\r\n";
            (void)wolfSSH_stream_send(c->ssh, (uint8_t *)msg,
                                      (uint32_t)strlen(msg));
        }
        irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, flags);
        task_exit();
        return;
    }

    /* Banner — straight to the SSH stream. */
    shell_puts("\r\n");
    shell_puts("SLM-OS Debug Shell (ssh)\r\n");
    shell_puts("Type 'help' for available commands.\r\n");
    shell_puts("\r\n");

    /* Run the normal REPL. Returns when the peer disconnects (the
     * shell_io_ssh `is_open` flips false) or the user types `exit`. */
    shell_run();

    shell_puts("\r\nbye\r\n");

    /* Teardown. */
    conn_shell_detach(c);

    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    conn_close_locked(c);
    spin_unlock_irqrestore(&g_mod_lock, flags);

    task_exit();
}

/* ---------------------------------------------------------------- */
/* Accept callback — runs on net_pump                                */
/* ---------------------------------------------------------------- */

static struct sshd_conn *alloc_conn_locked(void)
{
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        if (!g_conns[i].in_use) {
            return &g_conns[i];
        }
    }
    return NULL;
}

/* A slot's state at the start of a connection. g_mod_lock held. */
static void conn_init_locked(struct sshd_conn *c, struct tcp_pcb *pcb,
                             WOLFSSH_CTX *ctx)
{
    c->in_use      = true;
    c->pcb         = pcb;
    c->ssh         = NULL;
    c->rx_head     = 0;
    c->rx_tail     = 0;
    c->peer_closed = false;
    c->transport_lost = false;
    c->rx_pending  = NULL;
    c->session_id  = 0;
    c->in_preauth       = false;
    c->preauth_start    = 0;
    c->phase            = SSHD_PHASE_KEX;
    c->auth_not_checked = 0;
    secure_zero(c->pw_copy, sizeof(c->pw_copy));
    c->owner       = 0u;
    c->stopping    = false;
    c->authed      = false;
    c->ctx         = ctx;
    c->io          = NULL;
    c->sess        = NULL;
#if defined(ENABLE_BOOT_TESTS)
    c->test        = NULL;
#endif
    c->lock        = (spinlock_t)SPINLOCK_INIT;
}

/* What every daemon context carries: the IO callbacks and the user
 * authentication callback. */
static void sshd_ctx_wire(WOLFSSH_CTX *ctx)
{
    wolfSSH_SetIORecv(ctx, wolf_io_recv);
    wolfSSH_SetIOSend(ctx, wolf_io_send);
#if defined(NET_SSHD_DEMO_ALLOW_ALL) && NET_SSHD_DEMO_ALLOW_ALL
    wolfSSH_SetUserAuth(ctx, sshd_userauth_allow_all);
#else
    wolfSSH_SetUserAuth(ctx, sshd_userauth_passwd);
#endif
}

/* Point the slot's wolfSSH object back at the slot: its IO, and the
 * connection the user-auth callback gets (deadline, outcome). */
static void conn_bind_ssh(struct sshd_conn *c)
{
    wolfSSH_SetIOReadCtx(c->ssh,  c);
    wolfSSH_SetIOWriteCtx(c->ssh, c);
    wolfSSH_SetUserAuthCtx(c->ssh, c);
}

/* Start the slot's session task and record it as the slot's owner, before
 * the task can run. */
static bool conn_spawn_task(struct sshd_conn *c)
{
    char name[TASK_NAME_LEN];
    uart_snprintf(name, sizeof(name), "sshd-%u", (unsigned)c->session_id);

    struct task *t = task_create_with_priority(name, sshd_session_task,
                                               c, TASK_PRIORITY_IDLE);
    if (!t) return false;
    uint32_t generation = t->generation;
    c->owner = kill_defer_task_token_of(t, generation);
#if defined(ENABLE_BOOT_TESTS)
    if (c->test != NULL) {
        c->test->task       = t;
        c->test->generation = generation;
    }
#endif
    task_set_affinity(t, 0);
    scheduler_add_task(t);
    return true;
}

static err_t on_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || newpcb == NULL) return ERR_VAL;

    tcp_backlog_accepted(newpcb);

    /* #1648: a TRNG read failure after sshd started can demote the boot
     * to jitter-only; every new session's KEX would then draw from the
     * jitter pool, so new connections are refused (sessions already up
     * keep running). Logged once per boot; the abort is lwIP's
     * documented way to drop a pcb from the accept callback. */
    if (!rng_boot_entropy_ok()) {
        static bool logged;
        if (!logged) {
            logged = true;
            uart_printf("[SSHD] refusing new sessions: boot entropy is no "
                        "longer seeded (`rng status`; docs/security.md "
                        "\"Jitter-only boots\", #1648)\r\n");
        }
        tcp_abort(newpcb);
        return ERR_ABRT;
    }

    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    /* First give back the slots of session tasks that are gone. */
    conns_reap_locked();
    struct sshd_conn *c = alloc_conn_locked();
    if (!c) {
        spin_unlock_irqrestore(&g_mod_lock, flags);
        const char *msg = "sshd: pool exhausted\r\n";
        (void)tcp_write(newpcb, msg, (uint16_t)strlen(msg),
                        TCP_WRITE_FLAG_COPY);
        tcp_output(newpcb);
        tcp_close(newpcb);
        return ERR_MEM;
    }

    /* Initialize the slot. lock is the per-conn spin; mod-lock was
     * already taken above for the slot allocation; release it before
     * we touch the wolfSSH side (no wolfSSH state escapes this slot). */
    conn_init_locked(c, newpcb, g_ctx);
    c->session_id  = ++g_accepted;
    g_active++;
    spin_unlock_irqrestore(&g_mod_lock, flags);

    /* Create the wolfSSH connection on top of the shared CTX. */
    c->ssh = wolfSSH_new(c->ctx);
    if (!c->ssh) {
        irq_flags_t f2 = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, f2);
        return ERR_MEM;
    }
    conn_bind_ssh(c);

    /* Wire lwIP-side TCP callbacks now. */
    conn_wire_pcb(c, newpcb);

    /* Spawn the per-conn task to drive wolfSSH_accept. */
    if (!conn_spawn_task(c)) {
        irq_flags_t f2 = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, f2);
        return ERR_MEM;
    }

    return ERR_OK;
}

/* ---------------------------------------------------------------- */
/* Public API                                                        */
/* ---------------------------------------------------------------- */

int sshd_start(uint16_t port)
{
    /* #1648: no sshd on a jitter-only boot, whoever asks (autostart,
     * `sshd start`, net restart). Loading an existing host key needs no
     * random bytes, but every session's curve25519 KEX key and the
     * KEXINIT cookie come from the wolfCrypt DRBG, seeded from
     * rng_get_bytes: on such a boot an attacker who can guess the timer
     * samples could recover the session keys, and the password sent
     * inside the session. Checked first, so the refusal never depends on
     * the daemon's state. */
    if (!rng_require_seeded_boot("sshd start")) {
        return SSHD_E_ENTROPY;
    }
    /* Sessions whose task is gone: slots and shell sessions back before
     * the listener hands any out. */
    irq_flags_t rflags = spin_lock_irqsave(&g_mod_lock);
    conns_reap_locked();
    spin_unlock_irqrestore(&g_mod_lock, rflags);
    sshd_orphans_release();
    if (g_listen_pcb) {
        return (g_listen_port == port) ? SSHD_OK : SSHD_E_ALREADY_UP;
    }
    if (port == 0) port = SSHD_DEFAULT_PORT;

    /* Initialize wolfSSH (idempotent). */
    if (wolfSSH_Init() != WS_SUCCESS) {
        return SSHD_E_WOLF_INIT;
    }

    /* Route wolfSSH's WLOG output to uart_printf. The callback is
     * a no-op when DEBUG_WOLFSSH is undefined in user_settings.h
     * (which is the default — turn it on only for troubleshooting).
     * Idempotent; safe to set on each sshd_start. */
    wolfSSH_SetLoggingCb(slm_wolfssh_log_cb);

    /* Load (or first-boot-generate-and-persist) the Ed25519 host
     * keypair under /mnt/files/etc/ssh/. See kernel/net/ssh/host_key.c.
     * Re-loaded across sshd_stop/start cycles in case the operator
     * regenerated the key. */
    if (g_hostkey_raw_len == 0u) {
        int rc = host_key_load_or_generate(g_hostkey_raw);
        if (rc == HOST_KEY_E_ENTROPY) return SSHD_E_ENTROPY;   /* #1648 */
        if (rc != HOST_KEY_OK) return SSHD_E_NO_HOSTKEY;
        g_hostkey_raw_len = HOST_KEY_RAW_BUF_LEN;
    }

    /* Create the shared SERVER context. */
    if (!g_ctx) {
        g_ctx = wolfSSH_CTX_new(WOLFSSH_ENDPOINT_SERVER, NULL);
        if (!g_ctx) return SSHD_E_WOLF_INIT;

        sshd_ctx_wire(g_ctx);

        /* Convert the SLM-OS-native (seed || pub) layout into the
         * PKCS#8 DER form wolfSSH's WOLFSSH_FORMAT_RAW importer
         * actually expects (it requires bytes starting with 0x30,
         * the ASN.1 SEQUENCE tag — "RAW" in wolfSSH terminology is
         * "DER without PEM wrapper"). We materialise the DER each
         * sshd_start so the cached host-key buffer remains the
         * compact 64-byte seed||pub format on disk. */
        ed25519_key tmp_key;
        if (wc_ed25519_init(&tmp_key) != 0) {
            wolfSSH_CTX_free(g_ctx); g_ctx = NULL; return SSHD_E_NO_HOSTKEY;
        }
        if (wc_ed25519_import_private_key(g_hostkey_raw, HOST_KEY_PRIV_LEN,
                                          g_hostkey_raw + HOST_KEY_PRIV_LEN,
                                          HOST_KEY_PUB_LEN,
                                          &tmp_key) != 0) {
            wc_ed25519_free(&tmp_key);
            wolfSSH_CTX_free(g_ctx); g_ctx = NULL; return SSHD_E_NO_HOSTKEY;
        }

        /* DER form for Ed25519 PKCS#8 with embedded public key is at
         * most ~128 bytes; 160 leaves a safe margin. Use
         * wc_Ed25519KeyToDer (NOT wc_Ed25519PrivateKeyToDer) so the
         * DER carries both the 32-byte private seed AND the 32-byte
         * public key — wolfSSH's decoder branches on pubKeyLen and
         * calls wc_ed25519_import_private_key (which sets BOTH key->k
         * and key->p). The seed-only DER from
         * wc_Ed25519PrivateKeyToDer leaves key->p zero, which corrupts
         * the hram computation inside wc_ed25519_sign_msg (`key->p`
         * participates in line 512 of ed25519.c), producing signatures
         * the client can't verify. Found during #988 hardware
         * validation.
         *
         * The buffer carries the full private seed on the stack —
         * wipe it on every exit path (secure_zero defeats
         * dead-store-elim; the stack frame is reclaimed by the
         * scheduler when sshd_start's caller task returns). */
        uint8_t der[160];
        int der_len = wc_Ed25519KeyToDer(&tmp_key, der, (uint32_t)sizeof(der));
        wc_ed25519_free(&tmp_key);
        if (der_len <= 0) {
            secure_zero(der, sizeof(der));
            wolfSSH_CTX_free(g_ctx); g_ctx = NULL; return SSHD_E_NO_HOSTKEY;
        }

        int use_rc = wolfSSH_CTX_UsePrivateKey_buffer(g_ctx,
                                                     der,
                                                     (uint32_t)der_len,
                                                     WOLFSSH_FORMAT_RAW);
        secure_zero(der, sizeof(der));
        if (use_rc != WS_SUCCESS) {
            wolfSSH_CTX_free(g_ctx);
            g_ctx = NULL;
            return SSHD_E_NO_HOSTKEY;
        }
    }

    /* Listener bring-up runs on the shell task — hold the lwIP core
     * lock across the raw-API sequence (crypto/host-key work above
     * stays outside it). */
    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *pcb = tcp_new();
    if (!pcb) {
        lwip_core_unlock(lev);
        return SSHD_E_LISTEN_FAIL;
    }

    ip_addr_t any = {0};
    IP4_ADDR(&any, 0, 0, 0, 0);
    if (tcp_bind(pcb, &any, port) != ERR_OK) {
        tcp_close(pcb);
        lwip_core_unlock(lev);
        return SSHD_E_LISTEN_FAIL;
    }
    struct tcp_pcb *lpcb = tcp_listen_with_backlog(pcb, SSHD_MAX_SESSIONS);
    if (!lpcb) {
        tcp_close(pcb);
        lwip_core_unlock(lev);
        return SSHD_E_LISTEN_FAIL;
    }
    tcp_arg(lpcb, NULL);
    tcp_accept(lpcb, on_accept);

    g_listen_pcb  = lpcb;
    g_listen_port = port;
    lwip_core_unlock(lev);
    uart_printf("[SSHD] listening on port %u\r\n", (unsigned)port);
    return SSHD_OK;
}

static uint32_t sshd_end_sessions(void);
static uint32_t sshd_end_sessions_locked(void);

int sshd_stop(void)
{
    /* With or without a listener: an earlier stop has closed the listener
     * and asked the sessions to end, and a session whose task died since
     * (or one that a second listener-less call finds) still has to be
     * reclaimed. Only the console line depends on whether anything was
     * stopped. */
    const bool was_listening = (g_listen_pcb != NULL);
    sshd_release_listener();

    uint32_t asked = sshd_end_sessions();
    sshd_orphans_release();     /* of the dead sessions it just closed */
    if (!was_listening && asked == 0u) {
        return SSHD_OK;
    }
    if (asked > 0u) {
        uart_printf("[SSHD] stopped; %u session%s asked to end\r\n",
                    (unsigned)asked, (asked == 1u) ? "" : "s");
    } else {
        uart_printf("[SSHD] stopped\r\n");
    }
    return SSHD_OK;
}

static uint32_t sshd_end_sessions(void)
{
    /*
     * End the open sessions. A session's wolfSSH object and slot belong to
     * its task, which may be inside wolfSSH_accept at this moment (asleep
     * in the wait for its password check's turn, for up to the pre-auth
     * deadline): freeing them here let the task return into freed memory,
     * and a listener started again could hand the slot to a new connection
     * first (#1427). So the TCP side is closed and the task is asked to
     * end; it frees the object and gives the slot back itself. `sshd
     * status` shows `active` falling as the tasks finish. Only a slot
     * without a live task is closed here.
     */
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    uint32_t asked = sshd_end_sessions_locked();
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return asked;
}

static uint32_t sshd_end_sessions_locked(void)
{
    uint32_t asked = 0;
    conns_reap_locked();
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        struct sshd_conn *c = &g_conns[i];
        if (!c->in_use) continue;
        if (c->owner == 0u) {
            conn_close_locked(c);
        } else {
            /* Counted once: a second stop finds it asked already. */
            if (!c->stopping) asked++;
            conn_shutdown_locked(c);
        }
    }
    return asked;
}

void sshd_release_listener(void)
{
    sys_prot_t lev = lwip_core_lock();
    if (g_listen_pcb) {
        tcp_accept(g_listen_pcb, NULL);
        tcp_close(g_listen_pcb);
        g_listen_pcb  = NULL;
        g_listen_port = 0;
    }
    lwip_core_unlock(lev);
}

bool sshd_listening(void)
{
    return g_listen_pcb != NULL;
}

uint16_t sshd_listen_port(void)
{
    return g_listen_port;
}

void sshd_get_stats(struct sshd_stats *out)
{
    if (!out) return;
    /* So that `active` does not count a slot whose task is gone. */
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    conns_reap_locked();
    spin_unlock_irqrestore(&g_mod_lock, flags);
    sshd_orphans_release();
    out->sessions_cancelled   = g_sessions_cancelled;
    out->sessions_reaped      = g_sessions_reaped;
    out->running              = (g_listen_pcb != NULL);
    out->port                 = g_listen_port;
    out->connections_accepted = g_accepted;
    out->kex_completed        = g_kex_completed;
    out->kex_failed           = g_kex_failed;
    out->kex_timeouts         = g_kex_timeouts;
    out->auth_not_checked     = g_auth_not_checked;
    out->active               = g_active;
    out->last_kex_err         = g_last_kex_err;
    out->last_kex_cpu         = g_last_kex_cpu;
}

/* ---------------------------------------------------------------- */
/* Test hooks                                                        */
/* ---------------------------------------------------------------- */
/*
 * Declared in `sshd_test.h` (kernel/net/ssh/sshd_test.h) and consumed
 * only by kernel/tests/ (test_sshd.c, test_net.c). Kept always-on rather than
 * #ifdef-gated because the SSH module itself is already
 * `NET_SSHD`-gated at the CMake level — these few hundred bytes of
 * code only exist in builds that ship the daemon, and `--gc-sections`
 * removes them from production kernels that don't link the test
 * harness. The hooks rent a slot from `g_conns[]` (the same pool the
 * real listener uses), so tests must `sshd_test_release_slot` before
 * the real listener starts, or vice versa.
 */

void *sshd_test_take_slot(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    struct sshd_conn *c = alloc_conn_locked();
    if (c) {
        conn_init_locked(c, NULL, NULL);
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return c;
}

void sshd_test_release_slot(void *handle)
{
    struct sshd_conn *c = (struct sshd_conn *)handle;
    if (!c) return;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    c->in_use = false;
    spin_unlock_irqrestore(&g_mod_lock, flags);
}

struct shell_io *sshd_test_io_create(void *handle)
{
    struct sshd_conn *c = (struct sshd_conn *)handle;
    c->ssh = (WOLFSSH *)c;      /* not NULL; is_open() does not use it */
    struct shell_io *io = conn_io_create(c);
    c->ssh = NULL;
    return io;
}

void sshd_test_io_destroy(struct shell_io *io)
{
    shell_io_ssh_destroy(io);
}

void sshd_test_peer_gone(void *handle, bool reset)
{
    if (reset) {
        on_tcp_err(handle, ERR_RST);
    } else {
        (void)on_tcp_recv(handle, NULL, NULL, ERR_OK);
    }
}

void sshd_test_session_close(void *handle, struct shell_io *io)
{
    struct sshd_conn *c = (struct sshd_conn *)handle;
    WOLFSSH_CTX *ctx = c->ssh->ctx;
    shell_io_ssh_destroy(io);
    wolfSSH_free(c->ssh);
    wolfSSH_CTX_free(ctx);
    c->ssh = NULL;
    c->pcb = NULL;
}

struct shell_io *sshd_test_session_open(void *handle, uint32_t window,
                                        bool connected)
{
    struct sshd_conn *c = (struct sshd_conn *)handle;
    static struct tcp_pcb full_pcb;     /* zeroed: tcp_sndbuf() is 0 */

    WOLFSSH_CTX *ctx = wolfSSH_CTX_new(WOLFSSH_ENDPOINT_SERVER, NULL);
    if (ctx == NULL) return NULL;
    wolfSSH_SetIORecv(ctx, wolf_io_recv);
    wolfSSH_SetIOSend(ctx, wolf_io_send);

    WOLFSSH *ssh = wolfSSH_new(ctx);
    WOLFSSH_CHANNEL *ch = (ssh == NULL) ? NULL :
        ChannelNew(ssh, ID_CHANTYPE_SESSION, 1024u, 1024u);
    if (ch == NULL) {
        wolfSSH_free(ssh);
        wolfSSH_CTX_free(ctx);
        return NULL;
    }
    (void)ChannelUpdatePeer(ch, 0u, window, 32768u);
    (void)ChannelAppend(ssh, ch);
    wolfSSH_SetIOReadCtx(ssh,  c);
    wolfSSH_SetIOWriteCtx(ssh, c);
    ssh->acceptState = ACCEPT_CLIENT_SESSION_ESTABLISHED;
    ssh->isKeying    = 0;
    ssh->error       = WS_WANT_READ;

    c->ssh = ssh;
    c->pcb = connected ? &full_pcb : NULL;
    struct shell_io *io = conn_io_create(c);
    if (io == NULL) sshd_test_session_close(c, NULL);
    return io;
}

void sshd_test_session_keying(void *handle, bool on)
{
    ((struct sshd_conn *)handle)->ssh->isKeying = on ? 1 : 0;
}

/* A client that reads: takes every packet, however fast. */
static int test_io_send_taken(WOLFSSH *ssh, void *buf, uint32_t sz, void *ctx)
{
    (void)ssh;
    (void)buf;
    (void)ctx;
    return (int)sz;
}

void sshd_test_session_reads(void *handle)
{
    wolfSSH_SetIOSend(((struct sshd_conn *)handle)->ssh->ctx,
                      test_io_send_taken);
}

void sshd_test_session_adjust(void *handle, uint32_t add)
{
    /* RFC 4254 5.2 in a plain RFC 4253 packet: length 20, 10 bytes padding,
     * the message, the server's channel, the bytes to add. */
    uint8_t pkt[24] = { 0, 0, 0, 20, 10, MSGID_CHANNEL_WINDOW_ADJUST };
    struct sshd_conn *c = (struct sshd_conn *)handle;
    const uint32_t channel = c->ssh->channelList->channel;
    for (uint32_t i = 0; i < 4u; i++) {
        pkt[6u + i]  = (uint8_t)(channel >> (24u - 8u * i));
        pkt[10u + i] = (uint8_t)(add >> (24u - 8u * i));
    }
    (void)ring_push(c, pkt, sizeof(pkt));
}

uint32_t sshd_test_session_window(void *handle)
{
    return ((struct sshd_conn *)handle)->ssh->channelList->peerWindowSz;
}

/* Defensive reset: drop the `in_use` flag on every slot. Tests call
 * this at their start so a prior test that longjmp'd out of Unity's
 * assertion path (leaking slots) doesn't cascade into "no slots
 * available" failures on the next test. The real listener must NOT
 * be running when this is called — caller responsibility. */
void sshd_test_release_all_slots(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        g_conns[i].in_use = false;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
}

size_t sshd_test_ring_push(void *handle, const void *src, size_t n)
{
    if (!handle || !src) return 0;
    return ring_push((struct sshd_conn *)handle, (const uint8_t *)src, n);
}

size_t sshd_test_ring_pop(void *handle, void *dst, size_t n)
{
    if (!handle || !dst) return 0;
    return ring_pop((struct sshd_conn *)handle, (uint8_t *)dst, n, NULL);
}

uint16_t sshd_test_ring_free(void *handle)
{
    struct sshd_conn *c = (struct sshd_conn *)handle;
    if (!c) return 0;
    irq_flags_t flags = spin_lock_irqsave(&c->lock);
    uint16_t f = ring_free_locked(c);
    spin_unlock_irqrestore(&c->lock, flags);
    return f;
}

size_t sshd_test_ring_capacity(void)
{
    /* One byte reserved to distinguish full from empty (see ring_free_locked). */
    return SSHD_RX_RING_BYTES - 1u;
}

void sshd_test_attach_pcb(void *handle, struct tcp_pcb *pcb)
{
    struct sshd_conn *c = (struct sshd_conn *)handle;
    c->pcb = pcb;
    conn_wire_pcb(c, pcb);
}

int sshd_test_io_recv(void *handle, void *dst, uint32_t n)
{
    int rc = wolf_io_recv(NULL, dst, n, handle);
    if (rc > 0) return rc;
    return (rc == WS_CBIO_ERR_WANT_READ) ? 0 : -1;
}

bool sshd_test_at_eof(void *handle)
{
    struct sshd_conn *c = (struct sshd_conn *)handle;
    irq_flags_t flags = spin_lock_irqsave(&c->lock);
    bool eof = rx_at_eof_locked(c);
    spin_unlock_irqrestore(&c->lock, flags);
    return eof;
}

void sshd_test_close(void *handle)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    conn_close_locked((struct sshd_conn *)handle);
    spin_unlock_irqrestore(&g_mod_lock, flags);
}

bool sshd_test_preauth_expired(uint64_t start, uint64_t now,
                               uint64_t freq, uint32_t limit_s)
{
    return sshd_preauth_expired(start, now, freq, limit_s);
}

uint32_t sshd_test_preauth_timeout_s(void)
{
    return SSHD_PREAUTH_TIMEOUT_S;
}

int sshd_test_auth_result(int passwd_rc)
{
    switch (sshd_auth_result(passwd_rc)) {
    case WOLFSSH_USERAUTH_SUCCESS:     return SSHD_TEST_AUTH_SUCCESS;
    case WOLFSSH_USERAUTH_WOULD_BLOCK: return SSHD_TEST_AUTH_NOT_CHECKED;
    default:                           return SSHD_TEST_AUTH_FAILURE;
    }
}

uint32_t sshd_test_auth_disconnect_reason(int passwd_rc)
{
    return sshd_auth_disconnect_reason(passwd_rc);
}

#if defined(ENABLE_BOOT_TESTS)
/* ---------------------------------------------------------------- */
/* Tests: a pre-auth session with the daemon's own session task      */
/* ---------------------------------------------------------------- */

void sshd_test_set_preauth_ms(uint32_t ms)
{
    g_test_preauth_ms = ms;
}

/* What the session sends: note an SSH_MSG_DISCONNECT and its reason. Before
 * key exchange a packet is plain: length (4), padding length (1), message
 * id (1), then for a disconnect the reason (4). */
static int test_io_send_noted(WOLFSSH *ssh, void *buf, uint32_t sz, void *ctx)
{
    (void)ssh;
    struct sshd_conn *c = (struct sshd_conn *)ctx;
    const uint8_t *p = (const uint8_t *)buf;
    if (c != NULL && c->test != NULL && sz >= 10u && p[5] == MSGID_DISCONNECT) {
        c->test->disconnect_reason = ((uint32_t)p[6] << 24) |
            ((uint32_t)p[7] << 16) | ((uint32_t)p[8] << 8) | (uint32_t)p[9];
    }
    /* A connection that is closed already answers as wolf_io_send does
     * for a slot without a pcb. The message was offered, not taken. */
    if (c != NULL && c->test != NULL && c->test->send_fails) {
        return WS_CBIO_ERR_CONN_RST;
    }
    return (int)sz;
}

/*
 * wolfSSH_accept for a test's session: the first step hands the test's user
 * name and password to the context's registered user-auth callback with the
 * object's user-auth context, as wolfSSH's DoUserAuthRequestPassword does,
 * and maps the answer as that function does. After a failure answer wolfSSH
 * waits for the client's next message: later steps report WS_WANT_READ.
 */
static int sshd_test_accept_step(struct sshd_conn *c)
{
    struct sshd_test_login *l = c->test;
    WOLFSSH *ssh = c->ssh;

    if (l->no_request || l->steps != 0u) {
        l->steps++;
        /* Accepted, and the client has opened its session by now? */
        if (l->accepted &&
            sshd_preauth_expired_ms(l->accepted_at, timer_get_count(),
                                    timer_get_frequency(), l->open_wait_ms)) {
            return WS_SUCCESS;
        }
        ssh->error = WS_WANT_READ;
        return WS_FATAL_ERROR;
    }
    l->steps++;
    /* What happens while wolfSSH_accept runs, after the session task's own
     * look: the test's doing, on the session task. */
    if (l->in_step != NULL) {
        l->in_step(l);
    }
    if (l->step_fatal) {
        /* wolfSSH_accept found the connection closed under it. */
        ssh->error = WS_SOCKET_ERROR_E;
        return WS_FATAL_ERROR;
    }
    WS_UserAuthData d;
    memset(&d, 0, sizeof(d));
    const uint8_t type = l->not_password ? WOLFSSH_USERAUTH_PUBLICKEY
                                         : WOLFSSH_USERAUTH_PASSWORD;
    d.type        = type;
    d.username    = (const uint8_t *)l->user;
    d.usernameSz  = (uint32_t)strlen(l->user);
    d.sf.password.password   = (const uint8_t *)l->pw;
    d.sf.password.passwordSz = (uint32_t)strlen(l->pw);

    int answer = WOLFSSH_USERAUTH_FAILURE;      /* no callback: failure */
    if (ssh->ctx->userAuthCb != NULL) {
        answer = ssh->ctx->userAuthCb(type, &d, ssh->userAuthCtx);
    }
    l->auth_calls++;
    if (answer == WOLFSSH_USERAUTH_SUCCESS) {
        l->auth_answer = SSHD_TEST_AUTH_SUCCESS;
        if (l->open_wait_ms != 0u) {
            /* The client's channel open and shell request are still to
             * come: this step and the next ones want to read. */
            l->accepted_at = timer_get_count();
            l->accepted = true;
            ssh->error = WS_WANT_READ;
            return WS_FATAL_ERROR;
        }
        /* The client's remaining messages (channel open) take this long. */
        if (l->after_auth_ms != 0u) {
            task_sleep_ms(l->after_auth_ms);
        }
        return WS_SUCCESS;
    }
    if (answer == WOLFSSH_USERAUTH_WOULD_BLOCK) {
        l->auth_answer = SSHD_TEST_AUTH_NOT_CHECKED;
        ssh->error = WS_AUTH_PENDING;
        return WS_FATAL_ERROR;
    }
    l->auth_answer = SSHD_TEST_AUTH_FAILURE;    /* USERAUTH_FAILURE sent */
    ssh->error = WS_WANT_READ;
    return WS_FATAL_ERROR;
}

static void sshd_test_login_done(struct sshd_test_login *l, bool authed)
{
    l->authed = authed;
    l->done   = true;
}

bool sshd_test_login_start(struct sshd_test_login *l)
{
    l->handle = NULL;
    l->task = NULL;
    l->generation = 0;
    l->done = false;
    l->authed = false;
    l->disconnect_reason = 0;
    l->auth_calls = 0;
    l->auth_answer = -1;
    l->holding = false;
    l->pw_copy_wiped = false;
    l->left_queue = false;
    l->disconnect_attempts = 0;
    l->disconnects_sent = 0;
    l->steps = 0;
    l->accepted = false;
    l->accepted_at = 0;
    l->end_reason = -1;
    l->end_phase = -1;

    /* A context of its own, wired like the daemon's, with the send side
     * replaced; the slot holds it and frees it when it closes. */
    WOLFSSH_CTX *ctx = wolfSSH_CTX_new(WOLFSSH_ENDPOINT_SERVER, NULL);
    if (ctx == NULL) return false;
    sshd_ctx_wire(ctx);
    wolfSSH_SetIOSend(ctx, test_io_send_noted);

    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    conns_reap_locked();
    struct sshd_conn *c = alloc_conn_locked();
    if (c != NULL) {
        conn_init_locked(c, NULL, ctx);
        c->session_id = ++g_accepted;
        c->test = l;
        g_active++;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
    if (c == NULL) {
        wolfSSH_CTX_free(ctx);
        return false;
    }
    l->handle = c;

    c->ssh = wolfSSH_new(ctx);
    if (c->ssh != NULL) {
        conn_bind_ssh(c);
    }
    if (c->ssh == NULL || !conn_spawn_task(c)) {
        flags = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, flags);
        l->handle = NULL;
        return false;
    }
    return true;
}

bool sshd_test_slot_in_use(void *handle)
{
    const struct sshd_conn *c = (const struct sshd_conn *)handle;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    bool in_use = (c != NULL) && c->in_use;
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return in_use;
}

bool sshd_test_slot_has_ssh(void *handle)
{
    const struct sshd_conn *c = (const struct sshd_conn *)handle;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    bool has = (c != NULL) && c->in_use && c->ssh != NULL;
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return has;
}

void sshd_test_stop_sessions(void *handle, struct sshd_test_stop *out)
{
    /* What sshd_stop() does to the sessions (sshd_stop itself needs a
     * listener), and the state right after it, read in the same critical
     * section so that no session task has run in between. */
    const struct sshd_conn *c = (const struct sshd_conn *)handle;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    out->asked = sshd_end_sessions_locked();
    out->slot_held = (c != NULL) && c->in_use;
    out->ssh_kept  = (c != NULL) && c->in_use && c->ssh != NULL;
    out->free_slots = 0;
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        if (!g_conns[i].in_use) out->free_slots++;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
    sshd_orphans_release();     /* as sshd_stop() does */
}

uint32_t sshd_test_reap(void)
{
    /* What on_accept does before it looks for a free slot, then what the
     * new session's task does first. */
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    conns_reap_locked();
    uint32_t free_slots = 0;
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        if (!g_conns[i].in_use) free_slots++;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
    sshd_orphans_release();
    return free_slots;
}

uint32_t sshd_test_orphans_released(void)
{
    return g_orphans_released;
}

bool sshd_test_slot_has_shell(void *handle)
{
    const struct sshd_conn *c = (const struct sshd_conn *)handle;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    bool has = (c != NULL) && c->in_use && c->io != NULL && c->sess != NULL;
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return has;
}

uint32_t sshd_test_max_sessions(void)
{
    return SSHD_MAX_SESSIONS;
}

bool sshd_test_pw_copy_set(void *handle)
{
    /* The bytes themselves, whether or not the slot is in use: a slot that
     * was closed keeps its memory. */
    return conn_pw_copy_set((const struct sshd_conn *)handle);
}

bool sshd_test_rx_pending_put(void *handle, uint16_t n)
{
    struct sshd_conn *c = (struct sshd_conn *)handle;
    (void)net_stack_init_once();    /* pbuf_alloc needs lwIP's heap */
    sys_prot_t lev = lwip_core_lock();
    struct pbuf *p = (c->rx_pending == NULL)
                   ? pbuf_alloc(PBUF_RAW, n, PBUF_RAM) : NULL;
    if (p != NULL) {
        memset(p->payload, 0x5a, n);
        c->rx_pending = p;
    }
    lwip_core_unlock(lev);
    return p != NULL;
}

void sshd_test_buffered(void *handle, struct sshd_test_buffered *out)
{
    struct sshd_conn *c = (struct sshd_conn *)handle;
    sys_prot_t lev = lwip_core_lock();
    irq_flags_t flags = spin_lock_irqsave(&c->lock);
    out->ring_bytes = ring_used_locked(c);
    out->pending    = (c->rx_pending != NULL);
    out->at_eof     = rx_at_eof_locked(c);
    spin_unlock_irqrestore(&c->lock, flags);
    lwip_core_unlock(lev);
}

void sshd_test_set_release_hook(void (*hook)(int where))
{
    g_test_release_hook = hook;
}

uint32_t sshd_test_orphans_waiting(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    uint32_t n = g_orphan_count;
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return n;
}
#endif /* ENABLE_BOOT_TESTS */
