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

#include "config.h"
#include "host_key.h"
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
    bool             peer_closed;   /* FIN received or RST */

    /* Received bytes that did not fit the ring yet (#1687), after every
     * byte in it. Owned by the slot; changed under the lwIP core lock. */
    struct pbuf     *rx_pending;

    /* Stats */
    uint32_t         session_id;

    /* Taken by a test hook (sshd_test_take_slot), not by the listener.
     * sshd_test_release_all_slots() frees only such slots, so a test run
     * from `ktest` while sshd serves clients leaves their slots alone. */
    bool             test_owned;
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
static volatile int        g_last_kex_err;
static volatile uint32_t   g_last_kex_cpu;

/* Counts the calls of sshd_start() and sshd_stop(), whatever they return.
 * Autostart's host-key retry (sshd_autostart.c) reads it after each of its
 * own attempts and again before the next one: a change in between means
 * someone started or stopped sshd during the wait, and the retry gives way
 * instead of undoing that. */
static uint32_t            g_lifecycle_gen;

uint32_t sshd_lifecycle_generation(void)
{
    return __atomic_load_n(&g_lifecycle_gen, __ATOMIC_ACQUIRE);
}

static void lifecycle_changed(void)
{
    (void)__atomic_add_fetch(&g_lifecycle_gen, 1u, __ATOMIC_RELEASE);
}

#if defined(ENABLE_BOOT_TESTS)
/*
 * Test kernels only: the tasks of the test fixture that owns the SSH test
 * state (sshd_test.h, docs/testing.md "Tests on a live system"). `ktest`
 * runs the SSH tests on a board that has users, a host key and perhaps an
 * operator at the console, so:
 *   - passwd.c, host_key.c and sshd_autostart.c give these tasks, and no
 *     other, the fixture's own files in place of the password file, the
 *     host key pair and sshd.conf;
 *   - while the owner lives, sshd_start() and sshd_stop() called by any
 *     other task are refused (SSHD_E_TEST_FIXTURE), and sshd_stop() never
 *     closes a slot a test hook took.
 * A task is named by its slot and the slot's generation, so an owner that
 * was killed is told from a new task in the same slot.
 */
static struct {
    struct task *task;
    uint32_t     gen;
} g_fixture[2];                 /* [0] the owner, [1] a task it started */

static bool fixture_is(size_t i, const struct task *t)
{
    return t != NULL && g_fixture[i].task == t && g_fixture[i].gen == t->generation;
}

static bool fixture_owner_lives_locked(void)
{
    return g_fixture[0].task != NULL &&
           !task_is_over(g_fixture[0].task, g_fixture[0].gen);
}

bool sshd_test_fixture_task(void)
{
    const struct task *me = task_current();
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    const bool mine = fixture_is(0, me) || fixture_is(1, me);
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return mine;
}

bool sshd_test_fixture_begin(void)
{
    struct task *me = task_current();
    bool taken = false;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    if (me != NULL && (g_fixture[0].task == NULL || fixture_is(0, me))) {
        g_fixture[0].task = me;
        g_fixture[0].gen = me->generation;
        taken = true;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return taken;
}

void sshd_test_fixture_end(void)
{
    const struct task *me = task_current();
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    if (fixture_is(0, me)) {
        g_fixture[0].task = NULL;
        g_fixture[1].task = NULL;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
}

bool sshd_test_fixture_add_task(struct task *t)
{
    const struct task *me = task_current();
    bool added = false;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    if (fixture_is(0, me)) {
        g_fixture[1].task = t;
        g_fixture[1].gen = (t != NULL) ? t->generation : 0u;
        added = true;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return added;
}

bool sshd_test_fixture_abandoned(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    const bool abandoned = g_fixture[0].task != NULL && !fixture_owner_lives_locked();
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return abandoned;
}

void sshd_test_fixture_forget(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    if (!fixture_owner_lives_locked()) {
        g_fixture[0].task = NULL;
        g_fixture[1].task = NULL;
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
}

/* True when a fixture's owner lives and the running task is not one of the
 * fixture's: the daemon is not this caller's to start or stop now. */
static bool fixture_keeps_out(void)
{
    const struct task *me = task_current();
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    const bool out = fixture_owner_lives_locked() &&
                     !fixture_is(0, me) && !fixture_is(1, me);
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return out;
}

bool sshd_test_fixture_keeps_out(void)
{
    return fixture_keeps_out();
}
#endif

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
 */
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
    (void)ctx;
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

    char username[PASSWD_MAX_USERNAME_LEN + 1u];
    char password[PASSWD_MAX_PASSWORD_LEN + 1u];
    /* Lengths are already bounded by the early-return checks above. */
    memcpy(username, data->username, data->usernameSz);
    username[data->usernameSz] = '\0';
    memcpy(password, data->sf.password.password, data->sf.password.passwordSz);
    password[data->sf.password.passwordSz] = '\0';

    int rc = passwd_verify(username, password);

    /* Wipe the plaintext password from the stack before returning.
     * secure_zero is the standard helper (kernel/include/string.h)
     * — defeats dead-store-elim on the stack copy. */
    secure_zero(password, sizeof(password));

    return (rc == PASSWD_OK) ? WOLFSSH_USERAUTH_SUCCESS
                             : WOLFSSH_USERAUTH_FAILURE;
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

void sshd_invalidate_hostkey(void)
{
    /* Wipe the cached private+public buffer so the next sshd_start
     * re-runs the load path. Also tears down the cached CTX so its
     * cached PrivateKey is dropped. */
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    secure_zero(g_hostkey_raw, sizeof(g_hostkey_raw));
    g_hostkey_raw_len = 0u;
    if (g_ctx) {
        wolfSSH_CTX_free(g_ctx);
        g_ctx = NULL;
    }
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

static void conn_close_locked(struct sshd_conn *c)
{
    /* Idempotent: tolerate a double-call. Reachable when sshd_stop's
     * pool walk and the session task's own task_exit close race on
     * g_mod_lock — both end up calling this on the same slot. Without
     * the early-return, g_active would decrement twice for a single
     * connection (the > 0 guard keeps the counter from underflowing
     * but the count still drifts low).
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
    c->in_use = false;
    c->test_owned = false;
    if (g_active > 0) g_active--;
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

/* True once `limit_s` seconds of counter time have passed since
 * `start`. A zero `freq` (counter frequency unknown) never expires, so
 * a timer that isn't up can't drop every connection immediately.
 * Unsigned subtraction handles counter wrap. */
static bool sshd_preauth_expired(uint64_t start, uint64_t now,
                                 uint64_t freq, uint32_t limit_s)
{
    if (freq == 0u) {
        return false;
    }
    return (now - start) >= freq * (uint64_t)limit_s;
}

/* The shell's I/O on this connection; closed once the peer is (#1695). */
static struct shell_io *conn_io_create(struct sshd_conn *c)
{
    return shell_io_ssh_create(c->ssh, &c->peer_closed);
}

static void sshd_session_task(void *arg)
{
    struct sshd_conn *c = (struct sshd_conn *)arg;
    if (!c || !c->ssh) {
        task_exit();
        return;
    }

    /* Yield-loop on wolfSSH_accept until KEX + auth complete, a fatal
     * error, or the pre-auth deadline. timer_get_count() reads
     * CNTPCT/TSC, so the deadline holds even without timer IRQs. */
    bool kex_ok = false;
    uint64_t preauth_start = timer_get_count();
    uint64_t counter_freq  = timer_get_frequency();
    for (;;) {
        int ret = wolfSSH_accept(c->ssh);
        if (ret == WS_SUCCESS) {
            irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
            g_kex_completed++;
            spin_unlock_irqrestore(&g_mod_lock, flags);
            kex_ok = true;
            break;
        }
        int err = wolfSSH_get_error(c->ssh);
        if (err == WS_WANT_READ || err == WS_WANT_WRITE) {
            sleep_ms(10);
            /* If peer hung up while we were waiting, get out. */
            irq_flags_t flags = spin_lock_irqsave(&c->lock);
            bool closed = rx_at_eof_locked(c);
            spin_unlock_irqrestore(&c->lock, flags);
            if (closed) {
                irq_flags_t mflags = spin_lock_irqsave(&g_mod_lock);
                g_kex_failed++;
                g_last_kex_err = err;
                g_last_kex_cpu = cpu_id();
                spin_unlock_irqrestore(&g_mod_lock, mflags);
                uart_printf("[SSHD] conn %u: peer disconnected during KEX\r\n",
                            (unsigned)c->session_id);
                break;
            }
            if (sshd_preauth_expired(preauth_start, timer_get_count(),
                                     counter_freq, SSHD_PREAUTH_TIMEOUT_S)) {
                irq_flags_t mflags = spin_lock_irqsave(&g_mod_lock);
                g_kex_failed++;
                g_kex_timeouts++;
                g_last_kex_err = err;
                g_last_kex_cpu = cpu_id();
                spin_unlock_irqrestore(&g_mod_lock, mflags);
                uart_printf("[SSHD] conn %u: no KEX/auth within %u s, dropping\r\n",
                            (unsigned)c->session_id,
                            (unsigned)SSHD_PREAUTH_TIMEOUT_S);
                break;
            }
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

    if (!kex_ok) {
        irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, flags);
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
    struct shell_session *sess = shell_session_alloc();
    if (!sess) {
        const char *msg = "sshd: session pool exhausted\r\n";
        (void)wolfSSH_stream_send(c->ssh, (uint8_t *)msg,
                                  (uint32_t)strlen(msg));
        irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, flags);
        task_exit();
        return;
    }

    struct shell_io *io = conn_io_create(c);
    if (!io) {
        shell_session_free(sess);
        irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, flags);
        task_exit();
        return;
    }
    sess->io = io;
    shell_session_bind(task_current(), sess);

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
    shell_session_unbind(task_current());
    shell_io_ssh_destroy(io);
    shell_session_free(sess);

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
    c->in_use      = true;
    c->pcb         = newpcb;
    c->ssh         = NULL;
    c->rx_head     = 0;
    c->rx_tail     = 0;
    c->peer_closed = false;
    c->rx_pending  = NULL;
    c->session_id  = ++g_accepted;
    c->test_owned  = false;
    c->lock        = (spinlock_t)SPINLOCK_INIT;
    g_active++;
    spin_unlock_irqrestore(&g_mod_lock, flags);

    /* Create the wolfSSH connection on top of the shared CTX. */
    c->ssh = wolfSSH_new(g_ctx);
    if (!c->ssh) {
        irq_flags_t f2 = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, f2);
        return ERR_MEM;
    }
    wolfSSH_SetIOReadCtx(c->ssh,  c);
    wolfSSH_SetIOWriteCtx(c->ssh, c);

    /* Wire lwIP-side TCP callbacks now. */
    conn_wire_pcb(c, newpcb);

    /* Spawn the per-conn task to drive wolfSSH_accept. */
    char name[TASK_NAME_LEN];
    uart_snprintf(name, sizeof(name), "sshd-%u", (unsigned)c->session_id);

    struct task *t = task_create_with_priority(name, sshd_session_task,
                                               c, TASK_PRIORITY_IDLE);
    if (!t) {
        irq_flags_t f2 = spin_lock_irqsave(&g_mod_lock);
        conn_close_locked(c);
        spin_unlock_irqrestore(&g_mod_lock, f2);
        return ERR_MEM;
    }
    task_set_affinity(t, 0);
    scheduler_add_task(t);

    return ERR_OK;
}

/* ---------------------------------------------------------------- */
/* Public API                                                        */
/* ---------------------------------------------------------------- */

int sshd_start(uint16_t port)
{
#if defined(ENABLE_BOOT_TESTS)
    /* Before the counter: a refused caller did nothing to give way to. */
    if (fixture_keeps_out()) {
        return SSHD_E_TEST_FIXTURE;
    }
#endif
    lifecycle_changed();
    /* #1648: no sshd on a jitter-only boot, whoever asks (autostart,
     * `sshd start`, net restart). Loading an existing host key needs no
     * random bytes, but every session's curve25519 KEX key and the
     * KEXINIT cookie come from the wolfCrypt DRBG, seeded from
     * rng_get_bytes: on such a boot an attacker who can guess the timer
     * samples could recover the session keys, and the password sent
     * inside the session. Checked first, so the refusal never depends on
     * the daemon's state. (The lifecycle counter moves on every call, a
     * refused one included.) */
    if (!rng_require_seeded_boot("sshd start")) {
        return SSHD_E_ENTROPY;
    }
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
        if (rc == HOST_KEY_E_LOAD) return SSHD_E_HOSTKEY_READ; /* #1719 */
        if (rc != HOST_KEY_OK) return SSHD_E_NO_HOSTKEY;
        g_hostkey_raw_len = HOST_KEY_RAW_BUF_LEN;
    }

    /* Create the shared SERVER context. */
    if (!g_ctx) {
        g_ctx = wolfSSH_CTX_new(WOLFSSH_ENDPOINT_SERVER, NULL);
        if (!g_ctx) return SSHD_E_WOLF_INIT;

        wolfSSH_SetIORecv(g_ctx, wolf_io_recv);
        wolfSSH_SetIOSend(g_ctx, wolf_io_send);
#if defined(NET_SSHD_DEMO_ALLOW_ALL) && NET_SSHD_DEMO_ALLOW_ALL
        wolfSSH_SetUserAuth(g_ctx, sshd_userauth_allow_all);
#else
        wolfSSH_SetUserAuth(g_ctx, sshd_userauth_passwd);
#endif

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

int sshd_stop(void)
{
#if defined(ENABLE_BOOT_TESTS)
    if (fixture_keeps_out()) {
        return SSHD_E_TEST_FIXTURE;
    }
#endif
    lifecycle_changed();        /* also when nothing listens: see the counter */
    if (!g_listen_pcb) return SSHD_OK;

    sshd_release_listener();

    /* Tear down any open sessions (peer will see RST). */
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
#if defined(ENABLE_BOOT_TESTS)
        /* A slot a test hook took is the test's to close: it has no pcb,
         * and the test's own task still uses its wolfSSH object. */
        if (g_conns[i].test_owned) {
            continue;
        }
#endif
        if (g_conns[i].in_use) {
            conn_close_locked(&g_conns[i]);
        }
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);

    uart_printf("[SSHD] stopped\r\n");
    return SSHD_OK;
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
    out->running              = (g_listen_pcb != NULL);
    out->port                 = g_listen_port;
    out->connections_accepted = g_accepted;
    out->kex_completed        = g_kex_completed;
    out->kex_failed           = g_kex_failed;
    out->kex_timeouts         = g_kex_timeouts;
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
 * code only exist in builds that ship the daemon. They are in production
 * kernels of such builds too: the test files that call them are linked
 * into every image, and the build uses no `--gc-sections`. The hooks rent a slot from `g_conns[]` (the same pool the
 * real listener uses), so tests must `sshd_test_release_slot` before
 * the real listener starts, or vice versa.
 */

void *sshd_test_take_slot(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    struct sshd_conn *c = alloc_conn_locked();
    if (c) {
        c->in_use      = true;
        c->pcb         = NULL;
        c->ssh         = NULL;
        c->rx_head     = 0;
        c->rx_tail     = 0;
        c->peer_closed = false;
        c->rx_pending  = NULL;
        c->session_id  = 0;
        c->test_owned  = true;
        c->lock        = (spinlock_t)SPINLOCK_INIT;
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
    c->test_owned = false;
    spin_unlock_irqrestore(&g_mod_lock, flags);
}

#if defined(ENABLE_BOOT_TESTS)
/* Test kernels only: a slot taken the way on_accept() takes one for a
 * client (in use, not test-owned), without a pcb or a wolfSSH object, so a
 * test can check that the fixtures leave a client's slot alone. Released
 * with sshd_test_release_slot(). */
void *sshd_test_take_client_slot(void)
{
    void *handle = sshd_test_take_slot();
    if (handle != NULL) {
        irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
        ((struct sshd_conn *)handle)->test_owned = false;
        spin_unlock_irqrestore(&g_mod_lock, flags);
    }
    return handle;
}

bool sshd_test_slot_in_use(void *handle)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    const bool in_use = ((struct sshd_conn *)handle)->in_use;
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return in_use;
}

/* Why a test that takes slots or starts the daemon cannot run now, or NULL:
 * the daemon and every slot a test did not take are the operator's. */
const char *sshd_test_busy(void)
{
    const char *why = NULL;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    if (g_listen_pcb != NULL) {
        why = "sshd is running; this test needs it stopped (`sshd stop` first)";
    }
    for (size_t i = 0; why == NULL && i < SSHD_MAX_SESSIONS; i++) {
        if (g_conns[i].in_use && !g_conns[i].test_owned) {
            why = "an SSH connection is open; this test needs none";
        }
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return why;
}

size_t sshd_test_slots_taken(void)
{
    size_t n = 0;
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        if (g_conns[i].in_use && g_conns[i].test_owned) {
            n++;
        }
    }
    spin_unlock_irqrestore(&g_mod_lock, flags);
    return n;
}
#endif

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

/* Defensive reset: free every slot a test hook took. Tests call this at
 * their start so a prior test that longjmp'd out of Unity's assertion path
 * (leaking slots) doesn't cascade into "no slots available" failures on
 * the next test. A slot the listener gave to a client is not test-owned
 * and stays as it is: `ktest` can run these tests while sshd serves
 * clients, and clearing `in_use` on a live connection would hand its slot
 * to the next taker (#1518 review). */
void sshd_test_release_all_slots(void)
{
    irq_flags_t flags = spin_lock_irqsave(&g_mod_lock);
    for (size_t i = 0; i < SSHD_MAX_SESSIONS; i++) {
        if (g_conns[i].in_use && g_conns[i].test_owned) {
            g_conns[i].in_use = false;
            g_conns[i].test_owned = false;
        }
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
