/*
 * sshd.h - SSH daemon for SLM-OS (Phase 3 / #199).
 *
 * Single-port lwIP listener that hands each accepted connection to
 * wolfSSH for the SSH-2 protocol. The shell-channel routing into
 * `shell_session` is #199c's scope; #199a's acceptance criterion is
 * "OpenSSH client completes KEX and gets a clean 'no shell channel'
 * disconnect."
 *
 * Built only when `NET_SSHD=ON` (CMake gate). Independent of
 * `NET_SSHD_AUTOSTART` — the autostart driver (added in #199c) calls
 * `sshd_start` at boot when its config says so.
 */

#ifndef SSHD_H
#define SSHD_H

#include <stdbool.h>
#include <stdint.h>

#define SSHD_DEFAULT_PORT  2222     /* QEMU-friendly default; 22 once #199e
                                       lands the bootstrap gate */
#define SSHD_MAX_SESSIONS  4        /* per-instance cap; raises with the
                                       shell_session pool in #199c */

enum sshd_status_code {
    SSHD_OK             = 0,
    SSHD_E_NOT_INIT     = -1,
    SSHD_E_ALREADY_UP   = -2,
    SSHD_E_NO_HOSTKEY   = -3,
    SSHD_E_LISTEN_FAIL  = -4,
    SSHD_E_WOLF_INIT    = -5,
    SSHD_E_ENTROPY      = -6,   /* jitter-only boot entropy: refused (#1648) */
    SSHD_E_HOSTKEY_READ = -7,   /* the stored host key is there, but reading
                                   it failed (HOST_KEY_E_LOAD). The one start
                                   failure another attempt can cure: autostart
                                   retries it and no other code (#1719). A
                                   damaged key, a key that could not be made
                                   or imported: SSHD_E_NO_HOSTKEY */
#if defined(ENABLE_BOOT_TESTS)
    SSHD_E_TEST_FIXTURE = -8,   /* test kernels only: a test fixture owns the
                                   daemon (sshd_test_fixture_begin), and the
                                   caller is not one of its tasks */
#endif
};

struct sshd_stats {
    bool     running;
    uint16_t port;
    uint32_t connections_accepted;
    uint32_t kex_completed;          /* connections that reached WS_SUCCESS */
    uint32_t kex_failed;             /* connections that errored during accept */
    uint32_t kex_timeouts;           /* of kex_failed: hit the pre-auth deadline */
    uint32_t active;                 /* currently open sessions */
    /* Diagnostics surfaced for `sshd status` so operators can debug
     * a KEX failure even when the session task's uart_printf is
     * silenced by the Jetson cross-CPU UART policy. Last-failure
     * wins; cleared when kex_failed advances. */
    int      last_kex_err;           /* wolfSSH_get_error() return value */
    uint32_t last_kex_cpu;           /* cpu_logical_id() at the fail site */
};

/* Start the daemon listening on `port`. Returns SSHD_OK on success.
 * Idempotent if called twice with the same port; returns
 * SSHD_E_ALREADY_UP if a different port is requested while running.
 * SSHD_E_ENTROPY on a jitter-only boot (#1648, rng_boot_entropy_ok() false),
 * after the [RNG] refusal line; checked before anything else. */
int sshd_start(uint16_t port);

/* Stop accepting new connections and disconnect every open session. Does not
 * wait for them: a session's own task frees the session and its slot, as soon
 * as the command it runs returns, so `active` can stay above 0 for a while
 * and those slots are not given to new connections (#1427). Also ends the
 * sessions left when the listener is already closed. */
int sshd_stop(void);

/* A counter that changes on every call of sshd_start() or sshd_stop(),
 * successful or not. Two equal readings mean neither ran in between.
 * Used by autostart's host-key retry, which reads it under the shell
 * mutation lock. */
uint32_t sshd_lifecycle_generation(void);

/* Close the listen pcb and forget it, leaving open sessions alone.
 * Called by net_shutdown (#1415) under the lwIP core lock: sshd owns
 * its listen pcb, so sshd closes it and clears g_listen_pcb before the
 * stack goes down (net_init re-creates it through sshd_start). Open
 * sessions are not torn down here: net_shutdown aborts their pcbs,
 * on_tcp_err clears c->pcb and the session task closes its own slot.
 * Idempotent. */
void sshd_release_listener(void);

/* True while sshd holds a listen pcb; its port (0 when not listening). */
bool     sshd_listening(void);
uint16_t sshd_listen_port(void);

/* Fill `out` with current stats. Always succeeds when `out != NULL`. */
void sshd_get_stats(struct sshd_stats *out);

/* Internal accessor used by the `sshd fingerprint` shell verb to
 * compute the SHA-256 of the live public key. Returns NULL if no
 * host key has been loaded yet (sshd_start hasn't run). */
const uint8_t *sshd_internal_public_key(void);

/* Tell sshd to forget the cached host key so the next sshd_start
 * call re-reads it from disk (or regenerates if removed). Used by
 * `sshd regenerate-host-key`. Closes the listener. Sessions that are still
 * ending keep the wolfSSH context of the old key; it is freed with the last of
 * them. */
void sshd_invalidate_hostkey(void);

#endif /* SSHD_H */
