/*
 * sshd_test.h - Test-only hooks into sshd.c internals.
 *
 * Consumed only by kernel/tests/ (test_sshd.c, test_net.c). Implementations live at
 * the bottom of kernel/net/ssh/sshd.c (always compiled when NET_SSHD
 * is on, and linked into production kernels too: the test files that
 * call them are, and the build uses no --gc-sections).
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

/* Free every slot a test hook took (sshd_test_take_slot) that has no
 * session task. Defensive reset called at the start of each test that takes
 * slots; tolerates earlier tests that returned from a failed assertion
 * without releasing what they held. In a test kernel a slot the listener
 * gave to a client is left alone. */
void     sshd_test_release_all_slots(void);

/*
 * The fixture that owns the SSH test state (test kernels only; sshd.c has
 * the rules). A test that uses the password file, the host key, sshd.conf,
 * the daemon or its slots begins one first and ends it before it asserts:
 *   sshd_test_fixture_begin()     the running task becomes the owner; false
 *                                 when another task owns it (alive or not)
 *   sshd_test_fixture_end()       by the owner; also drops the added task
 *   sshd_test_fixture_add_task()  one more task of the owner's (a session
 *                                 task it started); replaces the last one
 *   sshd_test_fixture_task()      the running task is the owner or that task
 *   sshd_test_fixture_abandoned() the owner was killed before it ended
 *   sshd_test_fixture_forget()    drops an abandoned fixture (after its
 *                                 state was reset: test_harness.c)
 *   sshd_test_fixture_keeps_out() a live fixture, and the running task is
 *                                 not one of its tasks
 *   sshd_test_busy()              why no fixture may use the daemon or the
 *                                 pool now (sshd running, a connection
 *                                 open), or NULL
 *   sshd_test_slots_taken()       slots test hooks hold now
 * A kernel that is not a test kernel has none of this: begin fails there,
 * so such a test is skipped, and no task is ever a fixture's.
 */
struct task;
#if defined(ENABLE_BOOT_TESTS)
bool        sshd_test_fixture_begin(void);
void        sshd_test_fixture_end(void);
bool        sshd_test_fixture_add_task(struct task *t);
bool        sshd_test_fixture_task(void);
bool        sshd_test_fixture_abandoned(void);
void        sshd_test_fixture_forget(void);
bool        sshd_test_fixture_keeps_out(void);
const char *sshd_test_busy(void);
size_t      sshd_test_slots_taken(void);
#else
static inline bool sshd_test_fixture_begin(void) { return false; }
static inline void sshd_test_fixture_end(void) { }
static inline bool sshd_test_fixture_add_task(struct task *t) { (void)t; return false; }
static inline bool sshd_test_fixture_task(void) { return false; }
static inline bool sshd_test_fixture_abandoned(void) { return false; }
static inline void sshd_test_fixture_forget(void) { }
static inline bool sshd_test_fixture_keeps_out(void) { return false; }
static inline const char *sshd_test_busy(void) { return "not a test kernel"; }
static inline size_t sshd_test_slots_taken(void) { return 0; }
#endif

#if defined(ENABLE_BOOT_TESTS)
/* Test kernels only. A slot taken as the listener takes one for a client:
 * in use, and not freed by sshd_test_release_all_slots(). Release it with
 * sshd_test_release_slot(). */
void    *sshd_test_take_client_slot(void);
/* True while the slot is taken. */
bool     sshd_test_slot_in_use(void *handle);
#endif

/* A session as after a login: a slot, a real wolfSSH object from the
 * daemon's own CTX (made here, without a host key, if there is none) and the
 * daemon's own session task ("sshd-0"), which waits at the prompt. The client
 * takes all output and sends nothing. NULL if there is no slot or memory. The
 * sshd listener must not be running (#1427, #1802). */
void    *sshd_test_session_start(void);

/* enum conn_state of a slot, and whether its wolfSSH object exists. */
#define SSHD_TEST_FREE    0
#define SSHD_TEST_OPEN    1
#define SSHD_TEST_ENDING  2
#define SSHD_TEST_ORPHAN  3
int      sshd_test_slot_state(void *handle);
bool     sshd_test_slot_has_ssh(void *handle);

/* Prompts that such sessions have written since boot. */
uint32_t sshd_test_prompts_seen(void);

/* While on, the next packet such a session writes does not return: its task
 * sleeps inside wolfSSH_stream_send() with a block of the wolfSSL heap. */
void     sshd_test_hold_send(bool on);
bool     sshd_test_send_held(void);

/* Run `hook` in each sshd_start() between building a context and publishing
 * it; NULL ends that. And cache the host key as sshd_start() does (SSHD_*). */
void     sshd_test_before_publish(void (*hook)(void));
int      sshd_test_load_hostkey(void);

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

#endif /* SSHD_TEST_H */
