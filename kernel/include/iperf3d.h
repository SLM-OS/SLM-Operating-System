/*
 * iperf3-compatible server for SLM-OS (#25).
 *
 * A stock iperf3 client drives it exactly as it drives `iperf3 -s` on
 * Linux:
 *
 *   iperf3 -c <dut> -t 60 -O 2 -J              TCP, client -> DUT
 *   iperf3 -c <dut> -t 60 -O 2 -J -R           TCP, DUT -> client
 *   iperf3 -c <dut> -t 60 -O 2 -J -u -b 950M   UDP, client -> DUT
 *   iperf3 -c <dut> -t 60 -O 2 -J -u -b 950M -R
 *
 * One test at a time (a second client gets ACCESS_DENIED, as with
 * iperf3 -s). TCP -P 1..4; UDP -P 1; --bidir, SCTP and authentication
 * are refused with a SERVER_ERROR the client prints. All lwIP work runs
 * on CPU 0 under the core lock: the listener's callbacks from net_poll's
 * RX path, the senders from iperf3d_poll(). Nothing prints per packet.
 *
 * Shell: `iperf3d start [port] | stop | status`, or `iperf3 -s [-p port]`.
 * Autostart: CMake NET_IPERF3D_AUTOSTART=ON.
 */

#ifndef IPERF3D_H
#define IPERF3D_H

#include <stdbool.h>
#include <stdint.h>

/* Start listening (TCP + UDP on `port`, 5201 when 0). 0, or a negative
 * NET_E_* code. Idempotent while running on the same port. */
int iperf3d_start(uint16_t port);

/* Abort any test and close the listener. Safe when not running. */
void iperf3d_stop(void);

struct iperf3d_status {
    bool     listening;
    uint16_t port;
    bool     test_active;
    bool     udp;
    bool     reverse;
    int32_t  parallel;
    uint32_t tests_completed;
    uint32_t tests_failed;
    uint32_t clients_denied;
    /* Last finished test, server side: bytes in the measured span. */
    uint64_t last_bytes;
    uint64_t last_us;
    uint64_t last_retransmits;
    int64_t  last_udp_lost;
    int64_t  last_udp_packets;
    uint32_t last_cpu_milli;    /* reported cpu_util_total, percent x 1000 */
    const char *last_error;     /* NULL if the last test ended cleanly */
};

void iperf3d_get_status(struct iperf3d_status *out);

/* Boot autostart (NET_IPERF3D_AUTOSTART); no-op otherwise. */
void iperf3d_autostart(void);

#endif /* IPERF3D_H */
