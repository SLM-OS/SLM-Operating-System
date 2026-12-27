/*
 * shell_io_ssh.c - shell_io backend wrapping a wolfSSH stream.
 *
 * After wolfSSH_accept completes successfully, sshd_session_task
 * creates one of these and binds it to a shell_session — the same
 * REPL that drives UART/telnet then runs over the encrypted SSH
 * stream without any modifications.
 *
 * Read path:  shell REPL → read_char → wolfSSH_stream_read →
 *             (internally) our wolf_io_recv → ring buffer drained
 *             by net_pump's tcp_recv callback.
 *
 * Write path: shell command output → write → wolfSSH_stream_send →
 *             (internally) our wolf_io_send → tcp_write → lwIP.
 *
 * Blocking semantics: wolfSSH_stream_read returns `WS_WANT_READ`
 * when no plaintext is available; we yield-loop on that with
 * `sleep_ms(10)` until either data arrives, the peer disconnects,
 * or the shell task is being torn down. `try_read_char` translates
 * the same condition to "no data" without blocking. A write waits for
 * room in the send buffer or the channel window, and for the end of a
 * key exchange, for as long as the client is there; it returns when the
 * peer is gone. If another task waits for the shell command lock that this
 * one holds, or if this one runs the only SLM prompt there can be, it gives up
 * on a client that took nothing for SSH_LOCKED_WRITE_LIMIT_MS.
 */

#include "shell_io_ssh.h"

#include "kbuf.h"
#include "kill_defer.h"
#include "rng.h"
#include "shell.h"
#include "shell_session.h"
#include "slm_ffi.h"
#include "sshd_test.h"
#include "string.h"
#include "task.h"
#include "timer.h"
#include "uart.h"
#include "wolf_heap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wolfssh/ssh.h>
#include <wolfssh/error.h>
#include <wolfssh/internal.h>

struct ssh_io_ctx {
    WOLFSSH         *ssh;        /* borrowed — owner is sshd_conn */
    volatile bool    closed;     /* set by close() or a failed read/write */
    const volatile bool *peer_closed;   /* set by the TCP layer; sshd_conn's */
    struct ssh_wolf_call *call;  /* sshd_conn's */
    bool             binary_mode;
    char             read_holdover;
    bool             have_holdover;
};

/* Allocation wrapper: one kbuf_alloc covers both the shell_io vtable
 * and the per-session ctx, halving the per-session allocator hops. */
struct ssh_io_alloc {
    struct shell_io     io;
    struct ssh_io_ctx   ctx;
};

/* ---------------------------------------------------------------- */
/* Vtable ops                                                        */
/* ---------------------------------------------------------------- */

void shell_io_ssh_wolf_begin(struct ssh_wolf_call *call)
{
    while (!kill_defer_enter()) {
        task_sleep_ms(1);       /* the kill that is pending ends this task */
    }
    call->busy = true;
    wolf_heap_own_begin(call->owner);
}

void shell_io_ssh_wolf_end(struct ssh_wolf_call *call)
{
    wolf_heap_own_end(call->owner);
    call->busy = false;
    kill_defer_exit();
}

static int stream_read(const struct ssh_io_ctx *c, char *dst, uint32_t n)
{
    shell_io_ssh_wolf_begin(c->call);
    const int rc = wolfSSH_stream_read(c->ssh, (uint8_t *)dst, n);
    shell_io_ssh_wolf_end(c->call);
    return rc;
}

/* After wolfSSH_stream_read() returned `rc` <= 0: true when there is only
 * nothing to read yet, false when the session is over.
 *
 * Here the error is the place to look: the read clears it at the start and
 * returns WS_FATAL_ERROR both for "no data yet" and for a lost connection. The
 * exception is WS_BAD_ARGUMENT (no channel), returned before the clearing. */
static bool read_can_continue(const struct ssh_io_ctx *c, int rc)
{
    if (rc == WS_BAD_ARGUMENT) return false;
    int err = wolfSSH_get_error(c->ssh);
    /* A reply that does not fit the send buffer: hopeless without a peer. */
    if (err == WS_WANT_WRITE) return !*c->peer_closed;
    return err == WS_WANT_READ;
}

static int io_read_buf(struct shell_io *io, char *dst, int max_len)
{
    struct ssh_io_ctx *c = (struct ssh_io_ctx *)io->ctx;
    if (!c || c->closed) return -1;
    if (max_len <= 0)    return 0;

    /* Drain the one-byte holdover from try_read_char first. */
    int wrote = 0;
    if (c->have_holdover) {
        dst[wrote++] = c->read_holdover;
        c->have_holdover = false;
        if (wrote == max_len) return wrote;
    }

    for (;;) {
        int rc = stream_read(c, dst + wrote, (uint32_t)(max_len - wrote));
        if (rc > 0) return wrote + rc;

        if (read_can_continue(c, rc)) {
            if (wrote > 0) return wrote;
            sleep_ms(10);
            if (c->closed) return (wrote > 0) ? wrote : -1;
            continue;
        }
        /* Anything else is a disconnect / fatal. */
        c->closed = true;
        return (wrote > 0) ? wrote : -1;
    }
}

static int io_read_char(struct shell_io *io)
{
    char b;
    int n = io_read_buf(io, &b, 1);
    if (n <= 0) return -1;
    return (int)(uint8_t)b;
}

static int io_try_read_char(struct shell_io *io)
{
    struct ssh_io_ctx *c = (struct ssh_io_ctx *)io->ctx;
    if (!c || c->closed) return -1;

    if (c->have_holdover) {
        int b = (int)(uint8_t)c->read_holdover;
        c->have_holdover = false;
        return b;
    }

    char b;
    int rc = stream_read(c, &b, 1u);
    if (rc == 1) return (int)(uint8_t)b;
    if (rc > 0)  return (int)(uint8_t)b;   /* defensive — shouldn't happen */

    if (!read_can_continue(c, rc)) c->closed = true;
    return -1;
}

/* After wolfSSH_stream_send() returned `rc` <= 0: true when the send should be
 * tried again, after a short sleep if there was nothing to do; false when the
 * session is over.
 *
 * Decides on the return code. When the TCP connection is gone the send returns
 * WS_SOCKET_ERROR_E but leaves ssh->error as it was, usually WS_WANT_READ from
 * the last read: going by wolfSSH_get_error() alone, a writer retried for ever
 * (#1695). */
static bool write_can_continue(const struct ssh_io_ctx *c, int rc)
{
    WOLFSSH *ssh = c->ssh;
    if (rc == WS_WINDOW_FULL || rc == WS_REKEYING) {
        /* The client has to act first: widen the channel window, or finish
         * the key exchange. Its message is handled only by a receive, and
         * the session's one task is here, not in a read (#1814). Input that
         * arrives meanwhile stays in the channel's buffer for the next read. */
        ssh->error = WS_SUCCESS;    /* as wolfSSH_stream_read() does: a key
                                     * exchange fails on an old error */
        shell_io_ssh_wolf_begin(c->call);
        rc = wolfSSH_worker(ssh, NULL);
        shell_io_ssh_wolf_end(c->call);
        if (rc == WS_SUCCESS || rc == WS_CHAN_RXD || rc == WS_REKEYING) {
            return true;
        }
        /* A failed receive, unlike a failed send, always sets the error. */
        if (rc == WS_FATAL_ERROR) {
            rc = wolfSSH_get_error(ssh);
        }
    }
    if (rc != WS_WANT_WRITE && rc != WS_WANT_READ) {
        return false;
    }
    sleep_ms(5);
    return true;
}

/* How long a client that takes no output may hold up other sessions (#1814).
 * Either its command holds the shell command lock, and another command, perhaps
 * `kill` or `sshd`, waits for that; or it runs an SLM prompt, and every other
 * prompt is refused until that one ends. Otherwise a paused client keeps its
 * session for as long as it is there. */
#define SSH_LOCKED_WRITE_LIMIT_MS 60000u
static uint32_t g_locked_write_limit_ms = SSH_LOCKED_WRITE_LIMIT_MS;

void shell_io_ssh_test_set_locked_write_limit_ms(uint32_t ms)
{
    g_locked_write_limit_ms = ms ? ms : SSH_LOCKED_WRITE_LIMIT_MS;
}

/* Why the session has to end, or NULL while the write may wait on. `since`: when
 * the client last took output, or when the write began, so time without output
 * to send never counts. A command that starts to wait for the lock only after
 * the limit ends the session at once. A prompt needs no waiter: the others are
 * refused, not queued. */
static const char *locked_write_expired(uint64_t since)
{
    if (timer_get_count() - since <
        timer_get_frequency() * g_locked_write_limit_ms / 1000u) {
        return NULL;
    }
    if (rust_slm_prompt_is_mine() != 0) {
        return "its slm prompt blocks all others; stopping the prompt and "
               "closing the session";
    }
    return shell_mutation_lock_wanted() ?
           "blocks another command; closing the session" : NULL;
}

static void io_write(struct shell_io *io, const char *buf, size_t len)
{
    struct ssh_io_ctx *c = (struct ssh_io_ctx *)io->ctx;
    if (!c || c->closed || len == 0u) return;

    /* Single-writer contract: the bound shell task is the only writer
     * on this session. The shell core funnels every output through
     * `shell_puts` / `shell_io_write` which run from that task. If a
     * future commit publishes from a background task (telemetry-feed-
     * over-SSH, async `top`-style watchers), this routine must grow
     * proper serialisation — a sleeping primitive, NOT
     * `spin_lock_irqsave`: `wolfSSH_stream_send` runs AES-GCM, MAC,
     * `tcp_write`, and `tcp_output` per call (potentially milliseconds),
     * which is well outside the kernel's IRQ-disable budget. */
    size_t off = 0;
    uint64_t taken_at = timer_get_count();
    while (off < len && !c->closed) {
        /* Nobody is left to read this, and nothing would end a wait. */
        if (*c->peer_closed) {
            c->closed = true;
            break;
        }
        uint32_t chunk = (uint32_t)((len - off) < 1024u ? (len - off) : 1024u);
        shell_io_ssh_wolf_begin(c->call);
        int rc = wolfSSH_stream_send(c->ssh,
                                     (uint8_t *)(buf + off),
                                     chunk);
        shell_io_ssh_wolf_end(c->call);
        if (rc > 0) {
            off += (size_t)rc;
            taken_at = timer_get_count();
        } else if (!write_can_continue(c, rc)) {
            c->closed = true;
        } else {
            const char *why = locked_write_expired(taken_at);
            if (why != NULL) {
                uart_printf("[WARN] sshd: client took no output for over %u s "
                            "and %s\n",
                            (unsigned)(g_locked_write_limit_ms / 1000u), why);
                /* Every later write returns at once, and a prompt's next poll
                 * finds the session closed and stops it as `slm stop` does. */
                c->closed = true;
            }
        }
    }
}

static void io_flush(struct shell_io *io)
{
    (void)io;
    /* wolfSSH_stream_send flushes inside wolfssh; nothing to do here. */
}

static void io_close(struct shell_io *io)
{
    struct ssh_io_ctx *c = (struct ssh_io_ctx *)io->ctx;
    if (!c) return;
    c->closed = true;
}

static bool io_is_open(struct shell_io *io)
{
    /* `closed` alone is not enough: only a read or a write sets it, and a
     * command may do neither (#1695). */
    struct ssh_io_ctx *c = (struct ssh_io_ctx *)io->ctx;
    return (c != NULL) && !c->closed && !*c->peer_closed;
}

static bool io_echo_enabled(struct shell_io *io)
{
    (void)io;
    /* OpenSSH client does its own line editing in cooked mode —
     * but in this build we run cooked-line on the kernel side too
     * (no PTY emulation per #199c's documented scope). Echoing
     * locally matches what the operator expects from a familiar
     * shell. */
    return true;
}

static void io_set_binary_mode(struct shell_io *io, bool on)
{
    struct ssh_io_ctx *c = (struct ssh_io_ctx *)io->ctx;
    if (!c) return;
    c->binary_mode = on;
    /* SSH is already a binary-clean stream — flag is informational
     * for shell-side decisions (e.g. xput-bin disabling CRLF
     * normalisation). */
}

/* ---------------------------------------------------------------- */
/* Constructor / destructor                                          */
/* ---------------------------------------------------------------- */

struct shell_io *shell_io_ssh_create(WOLFSSH *ssh,
                                     const volatile bool *peer_closed,
                                     struct ssh_wolf_call *call)
{
    if (!ssh || !peer_closed || !call) return NULL;

    /* Single kbuf_alloc for the io + ctx pair. The ctx address is
     * derived from the io address (struct shell_io is the first
     * member of ssh_io_alloc), so shell_io_ssh_destroy can free both
     * by handing the outer struct's address back to kbuf. */
    struct ssh_io_alloc *a = kbuf_alloc(sizeof(*a));
    if (!a) return NULL;

    struct ssh_io_ctx *c  = &a->ctx;
    struct shell_io   *io = &a->io;

    c->ssh           = ssh;
    c->closed        = false;
    c->peer_closed   = peer_closed;
    c->call          = call;
    c->binary_mode   = false;
    c->have_holdover = false;
    c->read_holdover = 0;

    io->read_char       = io_read_char;
    io->try_read_char   = io_try_read_char;
    io->write           = io_write;
    io->flush           = io_flush;
    io->close           = io_close;
    io->is_open         = io_is_open;
    io->echo_enabled    = io_echo_enabled;
    io->read_buf        = io_read_buf;
    io->set_binary_mode = io_set_binary_mode;
    io->delivers_crlf   = true;
    io->ctx            = c;
    return io;
}

void shell_io_ssh_destroy(struct shell_io *io)
{
    if (!io) return;
    /* `io` is the first member of `struct ssh_io_alloc`, so the io
     * pointer aliases the outer allocation. Free the whole thing. */
    kbuf_free(io);
}
