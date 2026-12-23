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
 * the same condition to "no data" without blocking.
 */

#include "shell_io.h"

#include "kbuf.h"
#include "rng.h"
#include "shell_session.h"
#include "string.h"
#include "task.h"
#include "timer.h"
#include "uart.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wolfssh/ssh.h>
#include <wolfssh/error.h>

struct ssh_io_ctx {
    WOLFSSH         *ssh;        /* borrowed — owner is sshd_conn */
    volatile bool    closed;     /* set by close() or a failed read/write */
    const volatile bool *peer_closed;   /* set by the TCP layer; sshd_conn's */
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
        int rc = wolfSSH_stream_read(c->ssh,
                                     (uint8_t *)dst + wrote,
                                     (uint32_t)(max_len - wrote));
        if (rc > 0) return wrote + rc;

        int err = wolfSSH_get_error(c->ssh);
        if (err == WS_WANT_READ || err == WS_WANT_WRITE) {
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
    int rc = wolfSSH_stream_read(c->ssh, (uint8_t *)&b, 1u);
    if (rc == 1) return (int)(uint8_t)b;
    if (rc > 0)  return (int)(uint8_t)b;   /* defensive — shouldn't happen */

    int err = wolfSSH_get_error(c->ssh);
    if (err == WS_WANT_READ || err == WS_WANT_WRITE) return -1;
    c->closed = true;
    return -1;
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
    while (off < len) {
        uint32_t chunk = (uint32_t)((len - off) < 1024u ? (len - off) : 1024u);
        int rc = wolfSSH_stream_send(c->ssh,
                                     (uint8_t *)(buf + off),
                                     chunk);
        if (rc > 0) {
            off += (size_t)rc;
            continue;
        }
        int err = wolfSSH_get_error(c->ssh);
        if (err == WS_WANT_WRITE || err == WS_WANT_READ) {
            /* wolf_io_send hit pcb->snd_buf == 0. Yield briefly. */
            sleep_ms(5);
            if (c->closed) return;
            continue;
        }
        c->closed = true;
        break;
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
                                     const volatile bool *peer_closed)
{
    if (!ssh || !peer_closed) return NULL;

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
    io->ctx             = c;
    return io;
}

void shell_io_ssh_destroy(struct shell_io *io)
{
    if (!io) return;
    /* `io` is the first member of `struct ssh_io_alloc`, so the io
     * pointer aliases the outer allocation. Free the whole thing. */
    kbuf_free(io);
}
