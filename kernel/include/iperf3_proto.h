/*
 * iperf3 wire protocol, server side (#25) — pure code, no lwIP.
 *
 * Enough of the iperf3 3.x control protocol for a stock iperf3 client
 * (verified against 3.16) to run TCP and UDP tests in both directions
 * against SLM-OS:
 *
 *   client                               server
 *   connect :5201, 37-byte cookie  --->
 *                                  <---  PARAM_EXCHANGE (9)
 *   u32 BE length + JSON params    --->
 *                                  <---  CREATE_STREAMS (10)
 *   data streams: TCP connect + cookie, or UDP datagram "9876"
 *                                  <---  (UDP) reply "6789"
 *                                  <---  TEST_START (1), TEST_RUNNING (2)
 *   ... data for "time" + "omit" seconds ...
 *   TEST_END (4)                   --->
 *                                  <---  EXCHANGE_RESULTS (13)
 *   u32 BE length + JSON results   --->
 *                                  <---  u32 BE length + JSON results
 *                                  <---  DISPLAY_RESULTS (14)
 *   IPERF_DONE (16)                --->
 *
 * State bytes are single signed chars; ACCESS_DENIED (-1) goes to a
 * second client while a test runs; SERVER_ERROR (-2) is followed by
 * two u32 BE words (iperf3 i_errno, errno).
 *
 * Reference: ~/slmos-ref/iperf3/iperf-3.16/src/iperf_api.c
 * (send_parameters / get_parameters / send_results / get_results /
 * JSON_write), iperf_server_api.c, iperf_udp.c.
 *
 * Everything here is integer arithmetic: jitter is kept as 16 x J in
 * nanoseconds (RFC 3550 A.8 fixed point, no truncation bias) from
 * nanosecond arrival times, and reported in picoseconds, printed as
 * seconds with twelve decimals.
 */

#ifndef IPERF3_PROTO_H
#define IPERF3_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define IPERF3_PORT               5201
#define IPERF3_COOKIE_SIZE        37      /* 36 chars + NUL */
#define IPERF3_MAX_STREAMS        4       /* -P 1..4 for TCP; UDP is -P 1 */
#define IPERF3_JSON_MAX           4096    /* largest params/results JSON accepted */
#define IPERF3_DEFAULT_TCP_BLKSIZE (128u * 1024u)
#define IPERF3_DEFAULT_UDP_BLKSIZE 1460u
#define IPERF3_MAX_BLKSIZE        (128u * 1024u)

/* Control state bytes (iperf_api.h). */
enum iperf3_state {
    IPERF3_TEST_START       = 1,
    IPERF3_TEST_RUNNING     = 2,
    IPERF3_TEST_END         = 4,
    IPERF3_PARAM_EXCHANGE   = 9,
    IPERF3_CREATE_STREAMS   = 10,
    IPERF3_SERVER_TERMINATE = 11,
    IPERF3_CLIENT_TERMINATE = 12,
    IPERF3_EXCHANGE_RESULTS = 13,
    IPERF3_DISPLAY_RESULTS  = 14,
    IPERF3_IPERF_START      = 15,
    IPERF3_IPERF_DONE       = 16,
    IPERF3_ACCESS_DENIED    = -1,
    IPERF3_SERVER_ERROR     = -2,
};

/* UDP stream handshake words, sent in host (little-endian) byte order
 * by stock iperf3: the client's message arrives as "9876", the reply
 * goes out as "6789". */
#define IPERF3_UDP_CONNECT_MSG    0x36373839u
#define IPERF3_UDP_CONNECT_REPLY  0x39383736u

/* iperf3 i_errno values used in a SERVER_ERROR reply (iperf_api.h). */
#define IPERF3_IE_NUMSTREAMS      6    /* IENUMSTREAMS */
#define IPERF3_IE_UNIMP           13   /* IEUNIMP */
#define IPERF3_IE_BLOCKSIZE       7    /* IEBLOCKSIZE */

/* Test parameters sent by the client (send_parameters()). */
struct iperf3_params {
    bool     tcp;
    bool     udp;
    bool     sctp;
    bool     reverse;
    bool     bidirectional;
    bool     nodelay;
    bool     udp_counters_64bit;
    int32_t  omit;            /* seconds */
    int32_t  duration;        /* seconds ("time"); 0 with num/blockcount */
    uint64_t num;             /* -n bytes, 0 = unset */
    uint64_t blockcount;      /* -k blocks, 0 = unset */
    int32_t  parallel;
    uint32_t len;             /* block / datagram size, 0 = default */
    uint64_t bandwidth;       /* bits/s, 0 = unlimited */
    uint32_t pacing_timer_us;
    uint32_t mss;
    uint32_t window;
    char     client_version[16];
};

/* Parse the client's parameter JSON. 0 on success, -1 if malformed. */
int iperf3_params_parse(const char *json, size_t len, struct iperf3_params *p);

/*
 * 0 if this server runs the test, else the iperf3 i_errno for the
 * SERVER_ERROR reply. Also resolves defaults: len (128 KB TCP, 1460
 * UDP), parallel (>= 1).
 */
int iperf3_params_check(struct iperf3_params *p);

/* One stream's results (send_results()). */
struct iperf3_stream_result {
    int32_t  id;
    uint64_t bytes;
    int64_t  retransmits;     /* -1 when not a TCP sender */
    uint64_t jitter_ps;
    int64_t  errors;
    int64_t  omitted_errors;
    int64_t  packets;
    int64_t  omitted_packets;
    uint64_t start_us;        /* always 0 in practice */
    uint64_t end_us;          /* measurement span */
};

struct iperf3_results {
    uint32_t cpu_total_milli;   /* percent * 1000 */
    uint32_t cpu_user_milli;
    uint32_t cpu_system_milli;
    int32_t  sender_has_retransmits;   /* -1 receiver, 0/1 sender */
    const char *congestion_used;       /* TCP tests: the algorithm; NULL omits it */
    int32_t  nstreams;
    struct iperf3_stream_result s[IPERF3_MAX_STREAMS];
};

/* Format `r` as iperf3's results JSON (unformatted). Returns the length
 * written (excluding NUL), or -1 if it does not fit in cap. */
int iperf3_results_format(const struct iperf3_results *r, char *buf, size_t cap);

/* Parse a results JSON (the client's). Integers only: jitter and
 * times are read into ns / us. 0 on success, -1 if malformed. */
int iperf3_results_parse(const char *json, size_t len, struct iperf3_results *r);

/* CPU utilisation as iperf3 reports it (percent of one CPU, x1000)
 * from running ticks summed over CPUs and the wall ticks of one CPU.
 * 0 when no wall time passed. */
uint32_t iperf3_cpu_milli(uint64_t running_ticks, uint64_t wall_ticks);

/* Stream ids as iperf3 numbers them: 1, 3, 4, 5, ... */
int32_t iperf3_stream_id(int index);

/* -------------------------------------------------------------------------- */
/* Control-channel framing                                                     */
/* -------------------------------------------------------------------------- */

enum iperf3_ctrl_phase {
    IPERF3_PH_COOKIE = 0,
    IPERF3_PH_PARAM_LEN,
    IPERF3_PH_PARAM_JSON,
    IPERF3_PH_STREAMS,        /* waiting for data streams */
    IPERF3_PH_RUNNING,
    IPERF3_PH_RESULTS_LEN,
    IPERF3_PH_RESULTS_JSON,
    IPERF3_PH_WAIT_DONE,
    IPERF3_PH_DONE,
    IPERF3_PH_FAILED,
};

enum iperf3_ctrl_event {
    IPERF3_EV_NONE = 0,
    IPERF3_EV_COOKIE,         /* send PARAM_EXCHANGE */
    IPERF3_EV_PARAMS,         /* params parsed into c->params */
    IPERF3_EV_TEST_END,       /* send EXCHANGE_RESULTS */
    IPERF3_EV_RESULTS,        /* client results in c->json; send ours + DISPLAY_RESULTS */
    IPERF3_EV_DONE,           /* IPERF_DONE: close */
    IPERF3_EV_TERMINATE,      /* CLIENT_TERMINATE: abort the test */
    IPERF3_EV_ERROR,          /* protocol error (c->error says which) */
};

struct iperf3_ctrl {
    enum iperf3_ctrl_phase phase;
    uint8_t  cookie[IPERF3_COOKIE_SIZE];
    uint32_t have;            /* bytes gathered for the current field */
    uint8_t  lenbuf[4];
    uint32_t json_len;
    char     json[IPERF3_JSON_MAX + 1];
    struct iperf3_params params;
    const char *error;
};

void iperf3_ctrl_init(struct iperf3_ctrl *c);

/*
 * Feed control-channel bytes. Consumes bytes up to and including the
 * first one that completes an event, stores the event in *ev, and
 * returns the number of bytes consumed; call again with the rest.
 * *ev == IPERF3_EV_NONE means every byte was consumed.
 */
size_t iperf3_ctrl_input(struct iperf3_ctrl *c, const uint8_t *data, size_t len,
                         enum iperf3_ctrl_event *ev);

/* All data streams are connected: phase STREAMS -> RUNNING. */
void iperf3_ctrl_streams_ready(struct iperf3_ctrl *c);

/* Write the 4-byte big-endian length prefix for a JSON body. */
void iperf3_put_be32(uint8_t out[4], uint32_t v);
uint32_t iperf3_get_be32(const uint8_t in[4]);

/* -------------------------------------------------------------------------- */
/* UDP datagram header and receive accounting (iperf_udp.c)                    */
/* -------------------------------------------------------------------------- */

/* Header: u32 BE sec, u32 BE usec, then u32 BE (or u64 BE with
 * udp_counters_64bit) packet count, first packet = 1. */
size_t iperf3_udp_header_len(bool counters64);
void iperf3_udp_put_header(uint8_t *buf, uint64_t seq, uint64_t now_us, bool counters64);

struct iperf3_udp_rx {
    uint64_t bytes;           /* since the last omit reset */
    int64_t  packet_count;    /* highest sequence seen */
    int64_t  cnt_error;
    int64_t  outoforder;
    int64_t  omitted_packet_count;
    int64_t  omitted_cnt_error;
    int64_t  prev_transit_ns;
    int64_t  jitter16_ns;     /* 16 x jitter, nanoseconds */
    bool     have_first;
};

void iperf3_udp_rx_reset(struct iperf3_udp_rx *rx);
/* Account one datagram that arrived at now_us. Returns -1 if shorter
 * than the header (still counted in bytes, as iperf3 does). */
/* Same with the arrival time in nanoseconds (finer jitter). */
int iperf3_udp_rx_packet_ns(struct iperf3_udp_rx *rx, const uint8_t *pkt, size_t len,
                            bool counters64, uint64_t now_ns);
/* Current jitter in picoseconds. */
uint64_t iperf3_udp_rx_jitter_ps(const struct iperf3_udp_rx *rx);
int iperf3_udp_rx_packet(struct iperf3_udp_rx *rx, const uint8_t *pkt, size_t len,
                         bool counters64, uint64_t now_us);
/* End of the omit period (iperf_reset_stats()). */
void iperf3_udp_rx_omit_done(struct iperf3_udp_rx *rx);

#endif /* IPERF3_PROTO_H */
