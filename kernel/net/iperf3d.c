/*
 * iperf3-compatible server for SLM-OS (#25). See iperf3d.h for the
 * contract and iperf3_proto.h for the wire protocol.
 *
 * Threading: every function here runs on CPU 0 with the lwIP core lock
 * held — lwIP callbacks come from net_poll()'s RX path, iperf3d_poll()
 * is called by net_poll() inside the lock, and the shell entry points
 * take the (nestable) lock themselves.
 *
 * Data path: a TCP receiver acknowledges and frees every pbuf in its
 * recv callback (tcp_recved at once, so the advertised window stays
 * open); a TCP sender queues zero-copy tcp_write()s from one static,
 * never-modified 128 KB buffer, refilled from the sent callback and
 * from iperf3d_poll(); a UDP sender paces datagrams against the
 * client's -b rate from iperf3d_poll().
 */

#include "iperf3d.h"
#include "iperf3_proto.h"
#include "net.h"
#include "timer.h"
#include "debug.h"
#include "arch/sys_arch.h"
#include "sched.h"
#include "smp.h"

#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "lwip/pbuf.h"

#include <string.h>

/* Phase time limits (ms). */
#define I3_HANDSHAKE_TIMEOUT_MS  10000u   /* cookie + params */
#define I3_STREAMS_TIMEOUT_MS    30000u   /* waiting for data streams */
#define I3_RESULTS_TIMEOUT_MS    10000u   /* results exchange */
#define I3_RUN_GRACE_MS          10000u   /* past time + omit */
/* UDP sender: datagrams per iperf3d_poll() at most, so one poll never
 * holds the core lock for long. */
#define I3_UDP_BURST             64
#define I3_SENDBUF_SIZE          IPERF3_MAX_BLKSIZE

enum i3_stream_state {
    I3S_FREE = 0,
    I3S_COOKIE,      /* TCP connection, reading the 37-byte cookie */
    I3S_ACTIVE,
    I3S_CLOSED,
};

struct i3_stream {
    enum i3_stream_state st;
    struct tcp_pcb *pcb;           /* TCP stream, else NULL */
    uint8_t  cookie[IPERF3_COOKIE_SIZE];
    uint32_t have;
    bool     sender;
    int32_t  id;
    uint64_t start_us;             /* reset at the end of the omit period */
    /* TCP */
    uint64_t bytes;                /* receiver: since omit; sender: total queued */
    uint64_t bytes_omit;           /* sender: bytes at the end of omit */
    uint64_t retrans;              /* sender: since omit (sampled, see below) */
    uint8_t  last_nrtx;
    bool     last_infr;
    /* UDP */
    struct iperf3_udp_rx urx;
    uint64_t useq;                 /* sender: datagrams sent */
    uint64_t usent;                /* sender: bytes sent (total) */
    uint64_t usent_omit;
    uint64_t useq_omit;
};

/* Scheduler tick snapshot for cpu_util (see cpu_snapshot()). */
struct cpu_snap {
    uint64_t running;
    uint64_t wall;
};

/* Marker passed as tcp_arg for the control connection. */
static uint8_t ctrl_marker;

static struct {
    bool     listening;
    uint16_t port;
    struct tcp_pcb *listen;
    struct tcp_pcb *ctrl;
    struct iperf3_ctrl proto;
    struct iperf3_params prm;
    bool     have_params;
    int      nexpected;
    int      naccepted;
    struct i3_stream s[IPERF3_MAX_STREAMS];
    struct udp_pcb *udp;
    bool     running;
    bool     omitting;
    uint64_t t_start_us;
    uint64_t t_omit_end_us;
    uint64_t t_end_us;
    uint32_t phase_ms;             /* sys_now() at the last phase change */
    uint64_t send_limit;           /* -n / -k as sender, bytes; 0 = none */
    struct cpu_snap cpu0;          /* at TEST_RUNNING */
    uint64_t total_sent;
    char     results_json[1024];
    /* status */
    uint32_t tests_completed;
    uint32_t tests_failed;
    uint32_t denied;
    uint64_t last_bytes;
    uint64_t last_us;
    uint64_t last_retransmits;
    int64_t  last_udp_lost;
    int64_t  last_udp_packets;
    uint32_t last_cpu_milli;
    const char *last_error;
} g;

/* Payload for TCP and UDP sends: pseudo-random bytes (iperf3 sends
 * random data unless --repeating-payload), written once and then only
 * read, so zero-copy tcp_write() references stay valid until ACKed. */
static uint8_t i3_sendbuf[I3_SENDBUF_SIZE];
static bool    i3_sendbuf_ready;

/*
 * CPU utilisation for the results (iperf3's cpu_util_*), from the
 * scheduler's per-CPU tick accounting (CONFIG_AI_SCHEDULER builds:
 * Jetson and Pi 5 by default): running ticks summed over all CPUs over
 * the wall ticks of one CPU, so like iperf3's process figure it is a
 * percentage of one CPU and can exceed 100. A tick counts as running
 * when a non-idle task is current; net_pump polling counts, as Linux
 * counts softirq time. All SLM-OS code runs in the kernel, so it is
 * reported as system time and user is 0. Builds without the
 * accounting report 0.
 */
static void cpu_snapshot(struct cpu_snap *s)
{
    s->running = 0;
    s->wall = 0;
#ifdef CONFIG_AI_SCHEDULER
    uint32_t n = cpus_online;
    for (uint32_t c = 0; c < n && c < MAX_CPUS; c++) {
        struct cpu_runqueue *rq = sched_cpu_rq(c);
        if (rq != NULL) {
            s->running += rq->running_ticks;
            if (c == 0) {
                s->wall = rq->total_ticks;
            }
        }
    }
#endif
}

static uint32_t iperf3d_cpu_milli(const struct cpu_snap *a, const struct cpu_snap *b)
{
    return iperf3_cpu_milli(b->running - a->running, b->wall - a->wall);
}

static uint64_t now_ns(void)
{
    uint64_t c = timer_get_count();
    uint64_t f = timer_get_frequency();
    return (c / f) * 1000000000u + ((c % f) * 1000000000u) / f;
}

static uint64_t now_us(void)
{
    uint64_t c = timer_get_count();
    uint64_t f = timer_get_frequency();
    return (c / f) * 1000000u + ((c % f) * 1000000u) / f;
}

static void sendbuf_init(void)
{
    if (i3_sendbuf_ready) {
        return;
    }
    uint32_t x = 0x9E3779B9u ^ (uint32_t)timer_get_count();
    for (size_t i = 0; i < sizeof(i3_sendbuf); i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        i3_sendbuf[i] = (uint8_t)x;
    }
    i3_sendbuf_ready = true;
}

/* -------------------------------------------------------------------------- */
/* Teardown                                                                    */
/* -------------------------------------------------------------------------- */

/*
 * A raw-API callback that aborts its own pcb must return ERR_ABRT so
 * lwIP stops touching it. Callbacks record their pcb in cb_pcb; every
 * abort goes through pcb_abort(), which flags an abort of that pcb.
 */
static struct tcp_pcb *cb_pcb;
static bool cb_aborted;

static void pcb_abort(struct tcp_pcb *pcb)
{
    tcp_abort(pcb);
    if (pcb == cb_pcb) {
        cb_aborted = true;
    }
}

static void cb_enter(struct tcp_pcb *pcb)
{
    cb_pcb = pcb;
    cb_aborted = false;
}

static err_t cb_leave(void)
{
    err_t rc = cb_aborted ? ERR_ABRT : ERR_OK;
    cb_pcb = NULL;
    cb_aborted = false;
    return rc;
}

static void stream_drop(struct i3_stream *s, bool abort)
{
    if (s->pcb != NULL) {
        struct tcp_pcb *pcb = s->pcb;
        s->pcb = NULL;
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        if (abort || tcp_close(pcb) != ERR_OK) {
            pcb_abort(pcb);
        }
    }
    if (s->st != I3S_FREE) {
        s->st = I3S_CLOSED;
    }
}

static void udp_drop(void)
{
    if (g.udp != NULL) {
        udp_remove(g.udp);
        g.udp = NULL;
    }
}

static void ctrl_drop(bool abort)
{
    if (g.ctrl != NULL) {
        struct tcp_pcb *pcb = g.ctrl;
        g.ctrl = NULL;
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        if (abort || tcp_close(pcb) != ERR_OK) {
            pcb_abort(pcb);
        }
    }
}

/* End the current test (if any) and return to idle. */
static void test_reset(bool abort, const char *error)
{
    bool had_test = g.ctrl != NULL || g.have_params;
    for (int i = 0; i < IPERF3_MAX_STREAMS; i++) {
        stream_drop(&g.s[i], abort);
        memset(&g.s[i], 0, sizeof(g.s[i]));
    }
    udp_drop();
    ctrl_drop(abort);
    if (had_test && error != NULL) {
        g.tests_failed++;
        g.last_error = error;
    }
    g.have_params = false;
    g.running = false;
    g.omitting = false;
    g.nexpected = 0;
    g.naccepted = 0;
    g.total_sent = 0;
    g.send_limit = 0;
    iperf3_ctrl_init(&g.proto);
}

/* -------------------------------------------------------------------------- */
/* Control-channel output                                                      */
/* -------------------------------------------------------------------------- */

static bool ctrl_send(const void *buf, size_t len)
{
    if (g.ctrl == NULL) {
        return false;
    }
    if (tcp_write(g.ctrl, buf, (u16_t)len, TCP_WRITE_FLAG_COPY) != ERR_OK) {
        return false;
    }
    tcp_output(g.ctrl);
    return true;
}

static bool ctrl_send_state(int8_t st)
{
    uint8_t b = (uint8_t)st;
    return ctrl_send(&b, 1);
}

static void ctrl_send_server_error(int i_errno)
{
    uint8_t buf[9];
    buf[0] = (uint8_t)(int8_t)IPERF3_SERVER_ERROR;
    iperf3_put_be32(buf + 1, (uint32_t)i_errno);
    iperf3_put_be32(buf + 5, 0);
    (void)ctrl_send(buf, sizeof(buf));
}

/* -------------------------------------------------------------------------- */
/* Test start / stop                                                           */
/* -------------------------------------------------------------------------- */

static void tcp_stream_fill(struct i3_stream *s);

static void test_start_running(void)
{
    uint64_t t = now_us();
    iperf3_ctrl_streams_ready(&g.proto);
    g.running = true;
    g.t_start_us = t;
    cpu_snapshot(&g.cpu0);
    g.omitting = g.prm.omit > 0;
    g.t_omit_end_us = t + (uint64_t)g.prm.omit * 1000000u;
    g.phase_ms = sys_now();
    for (int i = 0; i < IPERF3_MAX_STREAMS; i++) {
        if (g.s[i].st == I3S_ACTIVE) {
            g.s[i].start_us = t;
        }
    }
    (void)ctrl_send_state(IPERF3_TEST_START);
    (void)ctrl_send_state(IPERF3_TEST_RUNNING);
    for (int i = 0; i < IPERF3_MAX_STREAMS; i++) {
        if (g.s[i].st == I3S_ACTIVE && g.s[i].pcb != NULL && g.s[i].sender) {
            tcp_stream_fill(&g.s[i]);
        }
    }
}

/* iperf_reset_stats() at the end of the omit period. */
static void omit_done(uint64_t t)
{
    g.omitting = false;
    for (int i = 0; i < IPERF3_MAX_STREAMS; i++) {
        struct i3_stream *s = &g.s[i];
        if (s->st != I3S_ACTIVE) {
            continue;
        }
        s->start_us = t;
        if (g.prm.udp) {
            if (s->sender) {
                s->usent_omit = s->usent;
                s->useq_omit = s->useq;
            } else {
                iperf3_udp_rx_omit_done(&s->urx);
            }
        } else if (s->sender) {
            s->bytes_omit = s->bytes;
            s->retrans = 0;
        } else {
            s->bytes = 0;
        }
    }
}

/* TEST_END: stop the data streams and build our results JSON. */
static void test_end(void)
{
    uint64_t t = now_us();
    if (g.omitting) {
        /* Test shorter than the omit period: report the whole run. */
        g.omitting = false;
    }
    g.running = false;
    g.t_end_us = t;

    struct iperf3_results r;
    memset(&r, 0, sizeof(r));
    struct cpu_snap cpu1;
    cpu_snapshot(&cpu1);
    r.cpu_total_milli = iperf3d_cpu_milli(&g.cpu0, &cpu1);
    r.cpu_system_milli = r.cpu_total_milli;
    r.cpu_user_milli = 0;
    g.last_cpu_milli = r.cpu_total_milli;
    bool server_sends = g.prm.reverse;
    r.sender_has_retransmits = !server_sends ? -1 : (g.prm.tcp ? 1 : 0);
    /* lwIP's congestion control is Reno with RFC 3465 byte counting
     * (slow start, congestion avoidance, fast retransmit, fast recovery
     * that ends on the first new ACK, no NewReno partial-ACK handling);
     * Linux names that algorithm "reno". */
    r.congestion_used = g.prm.tcp ? "reno" : NULL;
    uint64_t bytes = 0;
    uint64_t retrans = 0;
    int64_t lost = 0;
    int64_t packets = 0;
    g.last_us = 0;
    for (int i = 0; i < IPERF3_MAX_STREAMS; i++) {
        struct i3_stream *s = &g.s[i];
        if (s->st != I3S_ACTIVE && s->st != I3S_CLOSED) {
            continue;
        }
        if (s->id == 0) {
            continue;
        }
        struct iperf3_stream_result *o = &r.s[r.nstreams++];
        o->id = s->id;
        o->retransmits = -1;
        o->start_us = 0;
        o->end_us = t - s->start_us;
        if (g.prm.udp) {
            if (s->sender) {
                o->bytes = s->usent - s->usent_omit;
                o->packets = (int64_t)s->useq;
                o->omitted_packets = (int64_t)s->useq_omit;
            } else {
                o->bytes = s->urx.bytes;
                o->jitter_ps = iperf3_udp_rx_jitter_ps(&s->urx);
                o->errors = s->urx.cnt_error;
                o->omitted_errors = s->urx.omitted_cnt_error;
                o->packets = s->urx.packet_count;
                o->omitted_packets = s->urx.omitted_packet_count;
                lost += s->urx.cnt_error - s->urx.omitted_cnt_error;
                packets += s->urx.packet_count - s->urx.omitted_packet_count;
            }
        } else if (s->sender) {
            o->bytes = s->bytes - s->bytes_omit;
            o->retransmits = (int64_t)s->retrans;
            retrans += s->retrans;
        } else {
            o->bytes = s->bytes;
        }
        bytes += o->bytes;
        if (o->end_us > g.last_us) {
            g.last_us = o->end_us;
        }
    }
    if (iperf3_results_format(&r, g.results_json, sizeof(g.results_json)) < 0) {
        g.results_json[0] = '\0';
    }
    g.last_bytes = bytes;
    g.last_retransmits = retrans;
    g.last_udp_lost = lost;
    g.last_udp_packets = packets;

    for (int i = 0; i < IPERF3_MAX_STREAMS; i++) {
        stream_drop(&g.s[i], false);
    }
    udp_drop();
}

/* -------------------------------------------------------------------------- */
/* TCP data streams                                                            */
/* -------------------------------------------------------------------------- */

static void tcp_stream_fill(struct i3_stream *s)
{
    struct tcp_pcb *pcb = s->pcb;
    if (!g.running || pcb == NULL || !s->sender) {
        return;
    }
    bool queued = false;
    for (;;) {
        uint32_t room = tcp_sndbuf(pcb);
        if (room < TCP_MSS) {
            break;
        }
        if (tcp_sndqueuelen(pcb) + 4 >= TCP_SND_QUEUELEN) {
            break;
        }
        uint32_t n = room;
        if (g.send_limit != 0) {
            if (g.total_sent >= g.send_limit) {
                break;
            }
            uint64_t left = g.send_limit - g.total_sent;
            if (n > left) {
                n = (uint32_t)left;
            }
        }
        uint32_t off = (uint32_t)(s->bytes % I3_SENDBUF_SIZE);
        if (n > I3_SENDBUF_SIZE - off) {
            n = I3_SENDBUF_SIZE - off;
        }
        if (n > 0xFFFFu) {
            n = 0xFFFFu;
        }
        err_t err = tcp_write(pcb, i3_sendbuf + off, (u16_t)n, TCP_WRITE_FLAG_MORE);
        if (err != ERR_OK) {
            break;   /* ERR_MEM: queue full, retried from sent / poll */
        }
        s->bytes += n;
        g.total_sent += n;
        queued = true;
    }
    if (queued || pcb->unsent != NULL) {
        /* Also retry segments a full driver TX ring refused (ERR_MEM
         * from the netif): lwIP would otherwise wait for the next ACK or
         * its 250 ms fast timer. */
        tcp_output(pcb);
    }
}

static err_t data_sent_cb(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    (void)pcb;
    (void)len;
    struct i3_stream *s = arg;
    if (s != NULL) {
        tcp_stream_fill(s);
    }
    return ERR_OK;
}

static void data_err_cb(void *arg, err_t err)
{
    (void)err;
    struct i3_stream *s = arg;
    if (s != NULL) {
        s->pcb = NULL;   /* already freed by lwIP */
        if (s->st == I3S_COOKIE) {
            s->st = I3S_FREE;
        } else if (s->st != I3S_FREE) {
            s->st = I3S_CLOSED;
        }
    }
}

static bool all_streams_ready(void)
{
    return g.have_params && g.nexpected > 0 && g.naccepted == g.nexpected;
}

/* Cookie matched: the stream joins the test. Receive streams are
 * accepted before send streams, as iperf3's server does. */
static void stream_activate(struct i3_stream *s)
{
    s->st = I3S_ACTIVE;
    s->sender = g.prm.reverse;
    s->id = iperf3_stream_id(g.naccepted);
    g.naccepted++;
    iperf3_udp_rx_reset(&s->urx);
    if (s->pcb != NULL && g.prm.nodelay) {
        tcp_nagle_disable(s->pcb);
    }
    if (all_streams_ready()) {
        test_start_running();
    }
}

static err_t data_recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    struct i3_stream *s = arg;
    (void)err;
    if (s == NULL) {
        if (p != NULL) {
            tcp_recved(pcb, p->tot_len);
            pbuf_free(p);
        }
        return ERR_OK;
    }
    cb_enter(pcb);
    if (p == NULL) {
        /* Peer closed its side: the stream is finished. */
        bool pending = s->st == I3S_COOKIE;
        stream_drop(s, false);
        if (pending) {
            memset(s, 0, sizeof(*s));
        }
        return cb_leave();
    }

    u16_t total = p->tot_len;
    u16_t off = 0;
    if (s->st == I3S_COOKIE) {
        u16_t want = (u16_t)(IPERF3_COOKIE_SIZE - s->have);
        u16_t take = total < want ? total : want;
        pbuf_copy_partial(p, s->cookie + s->have, take, 0);
        s->have += take;
        off = take;
        if (s->have == IPERF3_COOKIE_SIZE) {
            s->cookie[IPERF3_COOKIE_SIZE - 1] = '\0';
            if (memcmp(s->cookie, g.proto.cookie, IPERF3_COOKIE_SIZE) == 0 &&
                g.naccepted < g.nexpected) {
                stream_activate(s);
            } else {
                uint8_t denied = (uint8_t)(int8_t)IPERF3_ACCESS_DENIED;
                tcp_recved(pcb, total);
                pbuf_free(p);
                (void)tcp_write(pcb, &denied, 1, TCP_WRITE_FLAG_COPY);
                g.denied++;
                stream_drop(s, false);
                memset(s, 0, sizeof(*s));
                return cb_leave();
            }
        }
    }
    if (s->st == I3S_ACTIVE && g.running && !s->sender) {
        s->bytes += (uint64_t)(total - off);
    }
    if (s->pcb == pcb) {
        tcp_recved(pcb, total);
    }
    pbuf_free(p);
    return cb_leave();
}

/* -------------------------------------------------------------------------- */
/* UDP data stream                                                             */
/* -------------------------------------------------------------------------- */

static void udp_recv_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                        const ip_addr_t *addr, u16_t port)
{
    (void)arg;
    if (p == NULL) {
        return;
    }
    struct i3_stream *s = &g.s[0];
    if (s->st == I3S_FREE) {
        /* The client's "connect" datagram: bind to its address and
         * answer, as iperf_udp_accept() does. */
        if (!g.have_params || g.naccepted >= g.nexpected ||
            udp_connect(pcb, addr, port) != ERR_OK) {
            pbuf_free(p);
            return;
        }
        pbuf_free(p);
        struct pbuf *r = pbuf_alloc(PBUF_TRANSPORT, 4, PBUF_RAM);
        if (r != NULL) {
            uint32_t reply = IPERF3_UDP_CONNECT_REPLY;
            uint8_t *b = r->payload;
            /* host (little-endian) order, as iperf3 writes it */
            b[0] = (uint8_t)reply;
            b[1] = (uint8_t)(reply >> 8);
            b[2] = (uint8_t)(reply >> 16);
            b[3] = (uint8_t)(reply >> 24);
            (void)udp_send(pcb, r);
            pbuf_free(r);
        }
        stream_activate(s);
        return;
    }
    if (s->st == I3S_ACTIVE && g.running && !s->sender) {
        uint8_t hdr[16];
        size_t hl = iperf3_udp_header_len(g.prm.udp_counters_64bit);
        u16_t got = pbuf_copy_partial(p, hdr, (u16_t)hl, 0);
        if (got == hl) {
            iperf3_udp_rx_packet_ns(&s->urx, hdr, p->tot_len,
                                    g.prm.udp_counters_64bit, now_ns());
        } else {
            s->urx.bytes += p->tot_len;
        }
    }
    pbuf_free(p);
}

static void udp_send_paced(struct i3_stream *s, uint64_t t)
{
    if (g.udp == NULL || !s->sender) {
        return;
    }
    uint32_t len = g.prm.len;
    for (int burst = 0; burst < I3_UDP_BURST; burst++) {
        if (g.prm.bandwidth != 0) {
            uint64_t elapsed = t - g.t_start_us;
            /* bits allowed so far vs bits sent (iperf_check_throttle) */
            if (s->usent * 8u * 1000000u >= g.prm.bandwidth * elapsed) {
                break;
            }
        }
        if (g.send_limit != 0 && s->usent >= g.send_limit) {
            break;
        }
        struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)len, PBUF_RAM);
        if (p == NULL) {
            break;
        }
        uint8_t *b = p->payload;
        size_t hl = iperf3_udp_header_len(g.prm.udp_counters_64bit);
        memcpy(b + hl, i3_sendbuf, len - hl);
        iperf3_udp_put_header(b, s->useq + 1, t, g.prm.udp_counters_64bit);
        err_t err = udp_send(g.udp, p);
        pbuf_free(p);
        if (err != ERR_OK) {
            break;   /* ring full: not counted, as iperf3 does */
        }
        s->useq++;
        s->usent += len;
    }
}

/* -------------------------------------------------------------------------- */
/* Control connection                                                          */
/* -------------------------------------------------------------------------- */

static void handle_params(void)
{
    g.prm = g.proto.params;
    int rc = iperf3_params_check(&g.prm);
    if (rc != 0) {
        ctrl_send_server_error(rc);
        test_reset(false, "unsupported parameters");
        return;
    }
    g.have_params = true;
    g.nexpected = g.prm.parallel;
    g.naccepted = 0;
    g.send_limit = 0;
    if (g.prm.reverse) {
        if (g.prm.num != 0) {
            g.send_limit = g.prm.num;
        } else if (g.prm.blockcount != 0) {
            g.send_limit = g.prm.blockcount * g.prm.len;
        }
    }
    sendbuf_init();
    if (g.prm.udp) {
        g.udp = udp_new();
        if (g.udp == NULL || udp_bind(g.udp, IP_ANY_TYPE, g.port) != ERR_OK) {
            ctrl_send_server_error(IPERF3_IE_UNIMP);
            test_reset(false, "UDP listener failed");
            return;
        }
        udp_recv(g.udp, udp_recv_cb, NULL);
    }
    g.phase_ms = sys_now();
    (void)ctrl_send_state(IPERF3_CREATE_STREAMS);
}

/* Returns true if the control pcb was closed (caller must stop). */
static bool handle_event(enum iperf3_ctrl_event ev)
{
    switch (ev) {
    case IPERF3_EV_COOKIE:
        g.phase_ms = sys_now();
        (void)ctrl_send_state(IPERF3_PARAM_EXCHANGE);
        return false;
    case IPERF3_EV_PARAMS:
        handle_params();
        return g.ctrl == NULL;
    case IPERF3_EV_TEST_END:
        test_end();
        g.phase_ms = sys_now();
        (void)ctrl_send_state(IPERF3_EXCHANGE_RESULTS);
        return false;
    case IPERF3_EV_RESULTS: {
        size_t n = strlen(g.results_json);
        uint8_t hdr[4];
        iperf3_put_be32(hdr, (uint32_t)n);
        if (n == 0 || !ctrl_send(hdr, 4) || !ctrl_send(g.results_json, n) ||
            !ctrl_send_state(IPERF3_DISPLAY_RESULTS)) {
            test_reset(true, "results send failed");
            return true;
        }
        g.phase_ms = sys_now();
        return false;
    }
    case IPERF3_EV_DONE:
        g.tests_completed++;
        g.last_error = NULL;
        g.have_params = false;
        test_reset(false, NULL);
        return true;
    case IPERF3_EV_TERMINATE:
        test_reset(true, "client terminated");
        return true;
    case IPERF3_EV_ERROR:
        test_reset(true, g.proto.error ? g.proto.error : "protocol error");
        return true;
    case IPERF3_EV_NONE:
    default:
        return false;
    }
}

static err_t ctrl_recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    (void)err;
    cb_enter(pcb);
    if (p == NULL) {
        /* Client went away. After DISPLAY_RESULTS that is a normal end. */
        if (g.proto.phase == IPERF3_PH_WAIT_DONE) {
            g.tests_completed++;
            g.last_error = NULL;
            g.have_params = false;
            test_reset(false, NULL);
        } else {
            test_reset(false, "client closed the control connection");
        }
        return cb_leave();
    }
    u16_t total = p->tot_len;
    bool closed = false;
    for (struct pbuf *q = p; q != NULL && !closed; q = q->next) {
        const uint8_t *d = q->payload;
        size_t n = q->len;
        while (n > 0 && !closed) {
            enum iperf3_ctrl_event ev;
            size_t used = iperf3_ctrl_input(&g.proto, d, n, &ev);
            d += used;
            n -= used;
            if (ev != IPERF3_EV_NONE) {
                closed = handle_event(ev);
            } else if (used == 0) {
                break;
            }
        }
    }
    if (!closed && g.ctrl == pcb) {
        tcp_recved(pcb, total);
    }
    pbuf_free(p);
    /* handle_event may have aborted this pcb: cb_leave() then returns
     * ERR_ABRT so lwIP does not touch it again. */
    return cb_leave();
}

static void ctrl_err_cb(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    g.ctrl = NULL;   /* freed by lwIP */
    test_reset(true, "control connection error");
}

static err_t accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || newpcb == NULL) {
        return ERR_VAL;
    }
    if (g.ctrl == NULL) {
        test_reset(true, NULL);
        g.ctrl = newpcb;
        tcp_arg(newpcb, &ctrl_marker);
        tcp_recv(newpcb, ctrl_recv_cb);
        tcp_err(newpcb, ctrl_err_cb);
        tcp_nagle_disable(newpcb);   /* TCP_NODELAY, as iperf3 sets */
        g.phase_ms = sys_now();
        return ERR_OK;
    }
    if (g.proto.phase == IPERF3_PH_STREAMS && g.prm.tcp) {
        for (int i = 0; i < IPERF3_MAX_STREAMS; i++) {
            if (g.s[i].st == I3S_FREE) {
                struct i3_stream *s = &g.s[i];
                memset(s, 0, sizeof(*s));
                s->st = I3S_COOKIE;
                s->pcb = newpcb;
                tcp_arg(newpcb, s);
                tcp_recv(newpcb, data_recv_cb);
                tcp_sent(newpcb, data_sent_cb);
                tcp_err(newpcb, data_err_cb);
                return ERR_OK;
            }
        }
    }
    /* Busy: ACCESS_DENIED, as iperf_accept() answers a second client. */
    uint8_t denied = (uint8_t)(int8_t)IPERF3_ACCESS_DENIED;
    g.denied++;
    tcp_arg(newpcb, NULL);
    tcp_recv(newpcb, data_recv_cb);
    (void)tcp_write(newpcb, &denied, 1, TCP_WRITE_FLAG_COPY);
    if (tcp_close(newpcb) != ERR_OK) {
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    return ERR_OK;
}

/* -------------------------------------------------------------------------- */
/* Poll (net_poll, core lock held)                                             */
/* -------------------------------------------------------------------------- */

static void sample_retransmits(struct i3_stream *s)
{
    /* lwIP keeps no per-connection retransmit total. Sample the RTO
     * retry count (nrtx, reset when an ACK advances) and entries into
     * fast recovery (TF_INFR) on every poll; the poll runs between
     * every RX batch under load, so this counts each RTO retry and
     * each fast retransmit unless two happen within one poll. */
    struct tcp_pcb *pcb = s->pcb;
    if (pcb == NULL) {
        return;
    }
    uint8_t nrtx = pcb->nrtx;
    if (nrtx > s->last_nrtx) {
        s->retrans += (uint64_t)(nrtx - s->last_nrtx);
    }
    s->last_nrtx = nrtx;
    bool infr = (pcb->flags & TF_INFR) != 0;
    if (infr && !s->last_infr) {
        s->retrans++;
    }
    s->last_infr = infr;
}

void iperf3d_poll(void)
{
    if (!g.listening || g.ctrl == NULL) {
        return;
    }
    uint32_t ms = sys_now();
    uint32_t in_phase = ms - g.phase_ms;
    switch (g.proto.phase) {
    case IPERF3_PH_COOKIE:
    case IPERF3_PH_PARAM_LEN:
    case IPERF3_PH_PARAM_JSON:
        if (in_phase > I3_HANDSHAKE_TIMEOUT_MS) {
            test_reset(true, "handshake timeout");
        }
        return;
    case IPERF3_PH_STREAMS:
        if (in_phase > I3_STREAMS_TIMEOUT_MS) {
            test_reset(true, "data streams did not connect");
        }
        return;
    case IPERF3_PH_RESULTS_LEN:
    case IPERF3_PH_RESULTS_JSON:
    case IPERF3_PH_WAIT_DONE:
        if (in_phase > I3_RESULTS_TIMEOUT_MS) {
            test_reset(true, "results exchange timeout");
        }
        return;
    case IPERF3_PH_RUNNING:
        break;
    default:
        return;
    }

    if (!g.running) {
        return;
    }
    uint64_t t = now_us();
    if (g.omitting && t >= g.t_omit_end_us) {
        omit_done(t);
    }
    if (g.prm.duration > 0) {
        uint64_t limit_ms = ((uint64_t)g.prm.duration + (uint64_t)g.prm.omit) * 1000u +
                            I3_RUN_GRACE_MS;
        if (in_phase > limit_ms) {
            test_reset(true, "test overran time + omit + grace");
            return;
        }
    }
    for (int i = 0; i < IPERF3_MAX_STREAMS; i++) {
        struct i3_stream *s = &g.s[i];
        if (s->st != I3S_ACTIVE || !s->sender) {
            continue;
        }
        if (g.prm.udp) {
            udp_send_paced(s, t);
            net_request_fast_poll();   /* pacing runs from the poll */
        } else {
            sample_retransmits(s);
            tcp_stream_fill(s);
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Public API                                                                  */
/* -------------------------------------------------------------------------- */

int iperf3d_start(uint16_t port)
{
    if (port == 0) {
        port = IPERF3_PORT;
    }
    sys_prot_t lev = lwip_core_lock();
    if (g.listening) {
        int rc = g.port == port ? NET_OK : NET_E_BUSY;
        lwip_core_unlock(lev);
        return rc;
    }
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (pcb == NULL) {
        lwip_core_unlock(lev);
        return NET_E_NO_MEM;
    }
    ip_addr_t any = IPADDR4_INIT(IPADDR_ANY);
    if (tcp_bind(pcb, &any, port) != ERR_OK) {
        tcp_close(pcb);
        lwip_core_unlock(lev);
        return NET_E_BUSY;
    }
    struct tcp_pcb *l = tcp_listen_with_backlog(pcb, 8);
    if (l == NULL) {
        tcp_close(pcb);
        lwip_core_unlock(lev);
        return NET_E_NO_MEM;
    }
    tcp_accept(l, accept_cb);
    g.listen = l;
    g.port = port;
    g.listening = true;
    iperf3_ctrl_init(&g.proto);
    lwip_core_unlock(lev);
    INFO("iperf3d: listening on port %u", (unsigned)port);
    return NET_OK;
}

void iperf3d_stop(void)
{
    sys_prot_t lev = lwip_core_lock();
    if (g.listening || g.ctrl != NULL) {
        test_reset(true, g.have_params ? "server stopped" : NULL);
    }
    if (g.listen != NULL) {
        tcp_accept(g.listen, NULL);
        tcp_close(g.listen);
        g.listen = NULL;
    }
    g.listening = false;
    lwip_core_unlock(lev);
}

void iperf3d_get_status(struct iperf3d_status *out)
{
    if (out == NULL) {
        return;
    }
    sys_prot_t lev = lwip_core_lock();
    out->listening = g.listening;
    out->port = g.port;
    out->test_active = g.ctrl != NULL;
    out->udp = g.prm.udp;
    out->reverse = g.prm.reverse;
    out->parallel = g.prm.parallel;
    out->tests_completed = g.tests_completed;
    out->tests_failed = g.tests_failed;
    out->clients_denied = g.denied;
    out->last_bytes = g.last_bytes;
    out->last_us = g.last_us;
    out->last_retransmits = g.last_retransmits;
    out->last_udp_lost = g.last_udp_lost;
    out->last_udp_packets = g.last_udp_packets;
    out->last_cpu_milli = g.last_cpu_milli;
    out->last_error = g.last_error;
    lwip_core_unlock(lev);
}

void iperf3d_autostart(void)
{
#if defined(NET_IPERF3D_AUTOSTART) && NET_IPERF3D_AUTOSTART
    if (!net_is_up() && net_init() != 0) {
        WARN("iperf3d: autostart: net_init failed — skipping");
        return;
    }
    int rc = iperf3d_start(IPERF3_PORT);
    if (rc != 0) {
        WARN("iperf3d: autostart: listen on %u failed (%d)", IPERF3_PORT, rc);
    }
#endif
}
