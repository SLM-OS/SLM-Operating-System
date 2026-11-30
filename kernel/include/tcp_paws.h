/*
 * RFC 7323 PAWS (Protection Against Wrapped Sequences) for lwIP (#25).
 *
 * lwIP 2.2's timestamp support (LWIP_TCP_TIMESTAMPS) only echoes the
 * peer's TSval; it never rejects an old duplicate. At 1 Gb/s the 32-bit
 * sequence space wraps in ~34 s, under 2*MSL, so a delayed duplicate
 * from the previous wrap could be accepted as new data. SLM-OS patches
 * tcp_parseopt()/tcp_process() (kernel/lib/lwip/src/core/tcp_in.c,
 * blocks marked "SLM-OS #25 PAWS") to apply RFC 7323 section 5.3 with
 * this pure test:
 *
 *   R1) a segment on a connection that negotiated timestamps, carrying
 *       a TSval older than TS.Recent (modulo 2^32), is not acceptable:
 *       it is dropped and answered with an ACK (unless it is a RST);
 *   R3) TS.Recent is updated only from an acceptable segment that
 *       covers Last.ACK.sent (lwIP's existing rule);
 *   and TS.Recent older than 24 days is treated as invalid (section
 *   5.5), so an idle connection is never locked out.
 *
 * Not done: RTTM. lwIP still samples RTT with its one-segment timer
 * (Karn), not from TSecr; the peer gets correct TSecr echoes, so its
 * RTTM works.
 */

#ifndef TCP_PAWS_H
#define TCP_PAWS_H

#include <stdint.h>

/* RFC 7323 section 5.5: 24 days in milliseconds (the TSval clock is
 * lwIP's sys_now(), 1 ms per tick). */
#define SLM_PAWS_IDLE_MS (24u * 24u * 3600u * 1000u)

/* 1 if the segment must be dropped by PAWS, 0 if it passes. */
static inline int slm_tcp_paws_reject(uint32_t tsval, uint32_t ts_recent,
                                      uint32_t now_ms, uint32_t ts_recent_ms)
{
    if ((int32_t)(tsval - ts_recent) >= 0) {
        return 0;
    }
    if ((uint32_t)(now_ms - ts_recent_ms) > SLM_PAWS_IDLE_MS) {
        return 0;   /* TS.Recent too old to trust */
    }
    return 1;
}

#endif /* TCP_PAWS_H */
