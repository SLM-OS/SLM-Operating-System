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

/* Free every slot that has no session task. Defensive reset called at the
 * start of each test that takes slots; tolerates earlier tests that
 * longjmp'd out of an assertion without releasing what they held. */
void     sshd_test_release_all_slots(void);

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

/* What the auth callback makes of a passwd_verify result (#1838): the
 * client is let in, is told the password is wrong (USERAUTH_FAILURE), or
 * is disconnected because the password was not checked. */
#define SSHD_TEST_AUTH_SUCCESS      0
#define SSHD_TEST_AUTH_FAILURE      1
#define SSHD_TEST_AUTH_NOT_CHECKED  2
int      sshd_test_auth_result(int passwd_rc);
/* The SSH disconnect reason code sent in the last case. */
uint32_t sshd_test_auth_disconnect_reason(int passwd_rc);

#if defined(ENABLE_BOOT_TESTS)
/*
 * A pre-auth session as on_accept makes one (#1838): a free slot, a wolfSSH
 * object on a context wired by the daemon's own sshd_ctx_wire(), bound to the
 * slot by conn_bind_ssh(), and the daemon's session task, started by
 * conn_start_task(). The task runs the pre-auth phase (the kill-deferred
 * section, the deadline, stop and kill requests, the not-checked disconnect,
 * closing the slot) and ends there: no shell. Two things are replaced. The
 * handshake: instead of wolfSSH_accept, one step hands `user` and `pw` to the
 * context's registered user-auth callback and maps its answer as wolfSSH
 * does. And the send side, which notes a disconnect message's reason code
 * instead of writing to a TCP connection.
 */
struct task;
struct sshd_test_login {
    /* Set by the test. */
    const char *user;
    const char *pw;
    uint32_t    after_auth_ms;      /* time the step that ends the handshake
                                       takes after a success answer, inside
                                       the step */
    uint32_t    open_wait_ms;       /* time the client takes to open its
                                       session after a success answer: the
                                       steps in between want to read, as
                                       wolfSSH_accept's do until the channel
                                       open and the shell request are in */
    bool        hold_after_auth;    /* after a login: take a shell session
                                       and shell I/O object, as a logged-in
                                       session does, and keep them until
                                       the session is asked to end */
    volatile bool send_fails;       /* the send side refuses every packet,
                                       as a connection that is closed
                                       already does */
    bool        no_request;         /* the client sends no authentication
                                       request: every accept step waits for
                                       its next message (key exchange) */
    bool        not_password;       /* the request is for another method
                                       than password */
    bool        step_fatal;         /* the first accept step does not get as
                                       far as the request: it fails with a
                                       socket error, as wolfSSH_accept does
                                       on a connection closed under it */
    void      (*in_step)(struct sshd_test_login *l);
                                    /* called in the first accept step, on
                                       the session task, before the request
                                       reaches the user-auth callback: what
                                       happens while wolfSSH_accept runs,
                                       after the session task's own look */
    /* Set by sshd_test_login_start(). */
    void        *handle;            /* the slot */
    struct task *task;              /* the session task */
    uint32_t     generation;
    /* Set by the session task. */
    volatile bool     done;         /* the pre-auth phase returned */
    volatile bool     authed;       /* ... with a login */
    volatile uint32_t disconnect_reason;    /* of the SSH_MSG_DISCONNECT it
                                               sent; 0: none */
    volatile uint32_t auth_calls;   /* calls of the user-auth callback */
    volatile int      auth_answer;  /* its answer, SSHD_TEST_AUTH_*; -1: none */
    volatile bool     holding;      /* hold_after_auth: it has both now */
    volatile bool     pw_copy_wiped;    /* the callback's copy of the
                                           password was all zero bytes
                                           when it returned */
    volatile bool     left_queue;       /* the check was given up while it
                                           waited for its turn */
    volatile uint32_t disconnect_attempts;  /* disconnect messages the
                                               session tried to send */
    volatile uint32_t disconnects_sent;     /* ... that the send side took */
    volatile uint32_t steps;        /* accept steps taken */
    volatile bool     accepted;     /* open_wait_ms: the password was
                                       accepted, at timer count accepted_at */
    uint64_t          accepted_at;
    volatile int      end_reason;   /* enum sshd_end (sshd.h) the session
                                       was ended for, and enum sshd_phase it
                                       was in then; -1: it was not ended
                                       that way (logged in, or a wolfSSH
                                       error). A password that was not
                                       checked: SSHD_END_NONE (no memory) or
                                       SSHD_END_DEADLINE */
    volatile int      end_phase;
};
bool     sshd_test_login_start(struct sshd_test_login *l);
/* The slot is still held (not CONN_FREE). Whether it still has its wolfSSH
 * object: sshd_test_slot_has_ssh() above. */
bool     sshd_test_slot_in_use(void *handle);
/* The pre-auth limit of sessions started from now on, in ms; 0: the daemon's. */
void     sshd_test_set_preauth_ms(uint32_t ms);
/* What sshd_stop() does to the open sessions, and the state right after
 * it, read before any session task could run (a caller on CPU 0): how many
 * sessions were asked to end for the first time, whether `handle`'s slot is
 * still held and still has its wolfSSH object, and how many slots a
 * listener started at that moment could hand out. */
struct sshd_test_stop {
    uint32_t asked;
    uint32_t free_slots;
    bool     slot_held;
    bool     ssh_kept;
};
void     sshd_test_stop_sessions(void *handle, struct sshd_test_stop *out);
/* What net_poll() and the end of a `kill` do, session_reap_poll(): notice
 * the session tasks that are gone and start the release task. Then waits,
 * 5 s at most, until no slot is CONN_ORPHAN. Returns the free slots. */
uint32_t sshd_test_reap(void);
/* Sessions the release task has released so far (`sshd status` reaped=). */
uint32_t sshd_test_orphans_released(void);
/* The slot is held and has a shell session and I/O object recorded. */
bool     sshd_test_slot_has_shell(void *handle);
uint32_t sshd_test_max_sessions(void);
/* Whether the slot's copy of a password being checked holds any byte of
 * one. Reads the slot's memory, in use or not. */
bool     sshd_test_pw_copy_set(void *handle);
/* Give the slot a received buffer of `n` bytes that is not in the ring yet
 * (rx_pending), as a chain larger than the ring's free space leaves. False
 * if it has one already or no buffer could be had. */
bool     sshd_test_rx_pending_put(void *handle, uint16_t n);
/* What the slot has received and not read. */
struct sshd_test_buffered {
    uint16_t ring_bytes;
    bool     pending;       /* a buffer not in the ring yet */
    bool     at_eof;        /* the stream is over and all of it was read */
};
void     sshd_test_buffered(void *handle, struct sshd_test_buffered *out);
/* Called by the task that releases a session (conn_release), between the
 * step that can be repeated and the release itself: `where` says which
 * task. NULL: none. A test stops the task there. */
#define SSHD_TEST_AT_ORPHAN_RELEASE 1   /* the release task, after a kill */
#define SSHD_TEST_AT_DETACH         2   /* the session's own task */
void     sshd_test_set_release_hook(void (*hook)(int where));
/* Killed sessions not released yet (slots in CONN_ORPHAN). */
uint32_t sshd_test_orphans_waiting(void);
#endif

#endif /* SSHD_TEST_H */
