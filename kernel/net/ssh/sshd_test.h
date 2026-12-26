/*
 * sshd_test.h - Test-only hooks into sshd.c internals.
 *
 * Consumed only by kernel/tests/ (test_sshd.c, test_net.c). Implementations live at
 * the bottom of kernel/net/ssh/sshd.c (always compiled when NET_SSHD
 * is on; dead-stripped from production kernels via --gc-sections).
 *
 * The hooks take and return `void *` rather than `struct sshd_conn *`
 * because that struct is deliberately opaque outside sshd.c.
 */

#ifndef SSHD_TEST_H
#define SSHD_TEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Rent a slot from the per-listener connection pool. Returns NULL if
 * SSHD_MAX_SESSIONS slots are already in use. */
void    *sshd_test_take_slot(void);
void     sshd_test_release_slot(void *handle);

/* Drop the `in_use` flag on every slot. Defensive reset called at the
 * start of each test that takes slots; tolerates earlier tests that
 * longjmp'd out of an assertion without releasing what they held. */
void     sshd_test_release_all_slots(void);

/* Direct access to the per-conn RX ring. */
size_t   sshd_test_ring_push(void *handle, const void *src, size_t n);
size_t   sshd_test_ring_pop (void *handle, void *dst,       size_t n);
uint16_t sshd_test_ring_free(void *handle);

/* Usable capacity (bytes). One less than the underlying buffer size
 * because the ring reserves a byte for full-vs-empty disambiguation. */
size_t   sshd_test_ring_capacity(void);

/* The shell_io a session on this slot gets, without a wolfSSH object: only
 * is_open() may be called. And what lwIP reports when the peer goes away: a
 * FIN, or a reset (#1695). */
struct shell_io;
struct shell_io *sshd_test_io_create(void *handle);
void     sshd_test_io_destroy(struct shell_io *io);
void     sshd_test_peer_gone(void *handle, bool reset);

/* A session on this slot with a real wolfSSH object and one open channel, on
 * which the client takes `window` more bytes; no keys, so packets are plain.
 * With `connected` the slot has a pcb whose send buffer is full, else none.
 * The last wolfSSH error is WS_WANT_READ, as after a read that found nothing.
 * NULL when out of memory; close with sshd_test_session_close(). The other
 * calls: start or end a key exchange, let the client take every packet from
 * now on (the window still limits it), push a client's WINDOW_ADJUST into the
 * RX ring, and read what is left of the window (#1695, #1814). */
struct shell_io *sshd_test_session_open(void *handle, uint32_t window,
                                        bool connected);
void     sshd_test_session_close(void *handle, struct shell_io *io);
void     sshd_test_session_keying(void *handle, bool on);
void     sshd_test_session_reads(void *handle);
void     sshd_test_session_adjust(void *handle, uint32_t add);
uint32_t sshd_test_session_window(void *handle);

/* How long a write waits for a client that takes nothing while another command
 * waits for the lock of its own, or while its own runs an SLM prompt; 0
 * restores the default (shell_io_ssh.c, #1814). */
void     shell_io_ssh_test_set_locked_write_limit_ms(uint32_t ms);

/* Wire an accepted pcb to a slot with the daemon's own callbacks, as
 * on_accept does, but with no wolfSSH object and no session task: the
 * test reads the stream itself (#1687). Call with the lwIP core lock
 * held (an accept callback has it). */
struct tcp_pcb;
void     sshd_test_attach_pcb(void *handle, struct tcp_pcb *pcb);

/* wolfSSH's receive callback: bytes read, 0 when there are none yet,
 * -1 at the end of the stream. */
int      sshd_test_io_recv(void *handle, void *dst, uint32_t n);

/* The session task's own end-of-stream check. */
bool     sshd_test_at_eof(void *handle);

/* The daemon's close path; also gives the slot back. */
void     sshd_test_close(void *handle);

/* Pre-auth deadline predicate used by the session task (#1067). */
bool     sshd_test_preauth_expired(uint64_t start, uint64_t now,
                                   uint64_t freq, uint32_t limit_s);
uint32_t sshd_test_preauth_timeout_s(void);

/* What the auth callback makes of a passwd_verify result (#1838): the
 * client is let in, is told the password is wrong (USERAUTH_FAILURE), or
 * is disconnected because the password was not checked. */
#define SSHD_TEST_AUTH_SUCCESS      0
#define SSHD_TEST_AUTH_FAILURE      1
#define SSHD_TEST_AUTH_NOT_CHECKED  2
int      sshd_test_auth_result(int passwd_rc);
/* The SSH disconnect reason code sent in the last case. */
uint32_t sshd_test_auth_disconnect_reason(int passwd_rc);
/* Milliseconds left of the pre-auth deadline: the longest the callback
 * waits for the password check's turn. */
uint32_t sshd_test_preauth_left_ms(uint64_t start, uint64_t now,
                                   uint64_t freq, uint32_t limit_s);

#endif /* SSHD_TEST_H */
