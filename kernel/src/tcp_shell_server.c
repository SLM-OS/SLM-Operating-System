/*
 * tcp_shell_server.c - TCP listener + per-connection session task
 *
 * See tcp_shell_server.h for the design. This file owns the
 * listening pcb and the accept callback; shell_io_tcp.c owns the
 * per-session I/O ring buffers; shell_session.c owns the session
 * pool; shell.c owns the REPL.
 */

#include "tcp_shell_server.h"
#include "shell.h"
#include "shell_io.h"
#include "shell_io_tcp.h"
#include "shell_session.h"
#include "spinlock.h"
#include "task.h"
#include "sched.h"
#include "uart.h"
#include "string.h"
#include "debug.h"

#include "lwip/tcp.h"
#include "lwip/err.h"
#include "lwip/ip_addr.h"
#include "lwip/stats.h"
#include "arch/sys_arch.h"   /* lwip_core_lock for task-context tcp_* calls */

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

static struct tcp_pcb *listen_pcb   = NULL;
static uint16_t         listen_port = 0;
static uint32_t         accepted_count = 0;

/* -------------------------------------------------------------------------- */
/* Session lifecycle stats + leak detection                                   */
/* -------------------------------------------------------------------------- */

/* Per-session leak threshold. Sessions normally retain a bit of
 * heap state until the pcb fully tears down (TIME_WAIT footprint
 * is ~120 bytes); this threshold is set well above that so a clean
 * close never trips the WARN. A real TX-COPY-buffer leak or pbuf
 * reference-count off-by-one will show up as multi-KB deltas. */
#ifndef NET_SHELL_TCP_LEAK_THRESHOLD_BYTES
#define NET_SHELL_TCP_LEAK_THRESHOLD_BYTES  1024u
#endif

static uint32_t sessions_opened          = 0;
static uint32_t sessions_closed          = 0;
static uint32_t peak_active              = 0;
static uint32_t leak_warnings            = 0;
static uint32_t total_suspicious_leak    = 0;
static int32_t  last_session_heap_delta  = 0;
static int32_t  max_session_heap_delta   = 0;

/*
 * Diagnostic snapshot. Each individual field is read with a
 * single-copy-atomic load (naturally aligned uint32_t / int32_t on
 * AArch64 and x86-64), but the snapshot as a whole is not
 * transactional — a reader on a different CPU can observe an
 * intermediate writer state (e.g. `sessions_closed` already
 * incremented but `last_session_heap_delta` not yet updated).
 * Same shape and rationale as `net_watchdog_get`. Acceptable
 * because nothing branches on this snapshot — `netstat` and the
 * M3 telemetry feed are the only consumers.
 */
void tcp_shell_server_get_stats(struct tcp_shell_server_stats *out) {
    if (!out) return;
    out->sessions_opened              = sessions_opened;
    out->sessions_closed              = sessions_closed;
    out->active                       = sessions_opened - sessions_closed;
    out->peak_active                  = peak_active;
    out->leak_warnings                = leak_warnings;
    out->total_suspicious_leak_bytes  = total_suspicious_leak;
    out->last_session_heap_delta_bytes = last_session_heap_delta;
    out->max_session_heap_delta_bytes  = max_session_heap_delta;
}

void tcp_shell_server_note_session_open(uint32_t session_id) {
    (void)session_id;
    sessions_opened++;
    uint32_t active = sessions_opened - sessions_closed;
    if (active > peak_active) peak_active = active;
}

void tcp_shell_server_note_session_close(uint32_t session_id,
                                         int32_t  heap_delta_bytes,
                                         const char *pool_attribution,
                                         const char *close_reason) {
    sessions_closed++;

    last_session_heap_delta = heap_delta_bytes;
    if (heap_delta_bytes > max_session_heap_delta) {
        max_session_heap_delta = heap_delta_bytes;
    }

    const char *reason =
        (close_reason && close_reason[0]) ? close_reason : "unknown";

    if (heap_delta_bytes > (int32_t)NET_SHELL_TCP_LEAK_THRESHOLD_BYTES) {
        leak_warnings++;
        total_suspicious_leak += (uint32_t)heap_delta_bytes;
        const char *attr = (pool_attribution && pool_attribution[0])
            ? pool_attribution : "";
        WARN("shell-tcp: session %u closed with +%d bytes still on lwIP heap "
             "(reason=%s, threshold=%u, measured post-tcp_close) — suspect leak%s",
             (unsigned)session_id, (int)heap_delta_bytes, reason,
             (unsigned)NET_SHELL_TCP_LEAK_THRESHOLD_BYTES, attr);
    } else {
        /* Heap is clean. Always log the close reason at INFO so
         * operators can tell at a glance whether a churning session
         * count is driven by peer FINs (clean client disconnects)
         * vs. peer RSTs (network reset) vs. local timeouts. The
         * pool_delta suffix is appended only when at least one
         * MEMP pool ended with a non-zero delta — it surfaces pool
         * leaks that the heap-only check misses (PBUF_POOL slots
         * not returned, etc.), which was the smoking gun for #588's
         * IPv6-frame leak.
         *
         * Use %d (not %+d) — kprintf only supports the `-` and `0`
         * flags (see kprintf.c top-of-file docs). %+d falls into the
         * default case which prints "%+d" literally and does NOT
         * consume the va_arg, so the next %s reads heap_delta_bytes
         * as a char* and prints garbage from wherever that integer
         * happens to point. Negative values still get a leading `-`
         * from %d. */
        const char *attr = (pool_attribution && pool_attribution[0])
            ? pool_attribution : "";
        INFO("shell-tcp: session %u closed: reason=%s heap_delta=%d pool_delta=%s",
             (unsigned)session_id, reason, (int)heap_delta_bytes, attr);
    }
}

/* -------------------------------------------------------------------------- */
/* Session task body                                                          */
/* -------------------------------------------------------------------------- */

/* Give back everything `sess` holds, and the session. On CPU 0, in task
 * context: by the session's own task at its end (`own_task`), or by the
 * release task after a kill, which may have stopped the first one anywhere
 * in here. So the part that must not be done twice is one IRQs-off step
 * with the end of the watch on the task. */
static void session_release(struct shell_session *sess, bool own_task)
{
    shell_session_close_resources(sess);

    irq_flags_t flags = own_task ? irq_save() : session_reap_cpu0_irqsave();
    struct shell_io *io = sess->io;
    if (io && own_task) {
        io->close(io);   /* signals the TCP backend that we are done */
    } else if (io) {
        shell_io_tcp_abort(io);
    }
    /* Note: the leak-detector close hook is *not* called here — it
     * fires from `shell_io_tcp_poll` immediately after `tcp_close(pcb)`
     * + `ctx_free`, which is the only point where lwIP has actually
     * released the unacked-TX state and the measurement reflects a
     * true leak (not TIME_WAIT residue). */
    if (own_task) {
        session_reap_unwatch(&sess->reap);
    } else {
        session_reap_done();
    }
    shell_session_free(sess);
    irq_restore(flags);
}

static void session_reap_release(struct session_reap *node)
{
    session_release((struct shell_session *)
                    ((char *)node - offsetof(struct shell_session, reap)), false);
}

/* The session's task was killed (#1802). */
static void session_task_killed(struct session_reap *node)
{
    struct shell_session *sess = (struct shell_session *)
        ((char *)node - offsetof(struct shell_session, reap));
    shell_session_task_killed(sess);
    sess->reap.release = session_reap_release;
    session_reap_post(&sess->reap);
}

static void session_task_entry(void *arg)
{
    struct shell_session *sess = (struct shell_session *)arg;
    if (!sess) {
        task_exit();
        return;   /* task_exit isn't marked noreturn; make control flow explicit */
    }

    shell_session_bind(task_current(), sess);

    /* Banner — goes over TCP via the bound session's io. */
    shell_puts("\r\n");
    shell_puts("SLM-OS Debug Shell (tcp)\r\n");
    shell_puts("Type 'help' for available commands.\r\n");
    shell_puts("\r\n");

    /* Run the normal REPL. Returns when the peer disconnects (read
     * returns -1) or when the session's io says closed. */
    shell_run();

    /* Teardown. The shell task is now the only user of sess/io; it
     * is safe to mark everything closed and release the pool slots. */
    shell_puts("\r\nbye\r\n");

    shell_session_unbind(task_current());
    session_release(sess, true);

    task_exit();
}

/* -------------------------------------------------------------------------- */
/* Accept callback — runs on net_pump                                         */
/* -------------------------------------------------------------------------- */

static err_t on_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || newpcb == NULL) {
        return ERR_VAL;
    }

    /* Don't let a single slow client monopolize lwIP's listen backlog.
     * Tell lwIP we've accepted the incoming SYN. */
    tcp_backlog_accepted(newpcb);

    struct shell_session *sess = shell_session_alloc();
    if (!sess) {
        /* Pool exhausted — tell the peer and drop. The 19-byte
         * message is short enough to fit in a single segment. */
        const char *msg = "Too many sessions\r\n";
        (void)tcp_write(newpcb, msg, (uint16_t)strlen(msg),
                        TCP_WRITE_FLAG_COPY);
        tcp_output(newpcb);
        tcp_close(newpcb);
        return ERR_MEM;
    }

    struct shell_io *io = shell_io_tcp_create(newpcb);
    if (!io) {
        shell_session_free(sess);
        tcp_close(newpcb);
        return ERR_MEM;
    }
    sess->io = io;
    /* Wire the session back into the TCP backend so telnet
     * subnegotiation can update window_cols / term_type and
     * IAC IP can flip interrupt_requested on this session. */
    shell_io_tcp_attach_session(io, sess);

    /* Spawn the session task. Pin to CPU 0 so it shares a CPU with
     * the net_pump task — the spinlock-based ring buffers are only
     * correct when net_pump's tcp_recv callback and the session
     * task's read_char both IRQ-disable on the same CPU (see
     * shell_io_tcp.c for the discussion). */
    char name[TASK_NAME_LEN];
    uart_snprintf(name, sizeof(name), "shell-tcp%u", sess->id);
    struct task *t = task_create_with_priority(name, session_task_entry,
                                               sess, TASK_PRIORITY_IDLE);
    if (!t) {
        /* Task allocation failed — graceful path mirrors pool
         * exhaustion. */
        shell_io_tcp_destroy(io);
        shell_session_free(sess);
        /* shell_io_tcp_destroy will let the next net_poll close the
         * pcb and free its ctx; don't tcp_close here. */
        return ERR_MEM;
    }
    task_set_affinity(t, 0);
    session_reap_watch(&sess->reap, t, session_task_killed);

    /* Bump the open counter. The heap-at-open snapshot is owned by
     * shell_io_tcp_create (it lives on tcp_shell_ctx so it can be
     * read at ctx_free time, after tcp_close has actually run). */
    tcp_shell_server_note_session_open(sess->id);

    scheduler_add_task(t);

    accepted_count++;
    return ERR_OK;
}

/* -------------------------------------------------------------------------- */
/* Public API                                                                 */
/* -------------------------------------------------------------------------- */

/*
 * NOTE: lwIP raw API calls here (tcp_new, tcp_bind, tcp_listen_with_backlog,
 * tcp_accept, tcp_close) run on the shell task, not on net_pump. A
 * timer preemption mid-call would let net_pump run tcp input/timers
 * against half-initialised pcb state, so the sequence holds the lwIP
 * core lock (lwip_core_lock — see kernel/net/sys_arch.c's locking-rule
 * block) for its duration.
 */
int tcp_shell_server_start(uint16_t port)
{
    if (listen_pcb) {
        return (listen_port == port) ? 0 : -1;
    }
    if (port == 0) {
        port = 2323;
    }

    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *pcb = tcp_new();
    if (!pcb) {
        lwip_core_unlock(lev);
        return -1;
    }

    ip_addr_t any = { 0 };
    IP4_ADDR(&any, 0, 0, 0, 0);  /* bind on all interfaces (QEMU is behind
                                  * host-side port forwarding anyway). */

    err_t err = tcp_bind(pcb, &any, port);
    if (err != ERR_OK) {
        tcp_close(pcb);
        lwip_core_unlock(lev);
        return -2;
    }

    struct tcp_pcb *lpcb = tcp_listen_with_backlog(pcb, MAX_TCP_SHELL_SESSIONS);
    if (!lpcb) {
        tcp_close(pcb);
        lwip_core_unlock(lev);
        return -3;
    }

    tcp_accept(lpcb, on_accept);
    listen_pcb  = lpcb;
    listen_port = port;
    lwip_core_unlock(lev);

    uart_printf("[TCPSH] Listening on 0.0.0.0:%u (unauthenticated — trusted networks only)\r\n",
                (unsigned)port);
    return 0;
}

void tcp_shell_server_stop(void)
{
    if (!listen_pcb) {
        return;
    }
    sys_prot_t lev = lwip_core_lock();
    tcp_close(listen_pcb);
    listen_pcb  = NULL;
    listen_port = 0;
    lwip_core_unlock(lev);
}

bool     tcp_shell_server_running(void)  { return listen_pcb != NULL; }
uint16_t tcp_shell_server_port(void)     { return listen_port; }
uint32_t tcp_shell_server_accepted(void) { return accepted_count; }
