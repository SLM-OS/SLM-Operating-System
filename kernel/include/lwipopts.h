/**
 * lwIP Options for SLM-OS
 *
 * This file configures which lwIP features are enabled and sets
 * buffer sizes and pool counts appropriate for our embedded use case.
 *
 * Key decisions:
 * - NO_SYS=1: Single-threaded mode (polled, no OS threading)
 * - Static memory pools (no malloc)
 * - ICMP enabled for ping
 * - DHCP enabled for automatic configuration
 * - TCP/UDP enabled
 * - DNS + altcp enabled for HTTP client support
 */

#ifndef LWIPOPTS_H
#define LWIPOPTS_H

/* -------------------------------------------------------------------------- */
/* Throughput knobs (#25)                                                      */
/* -------------------------------------------------------------------------- */
/*
 * Every buffer size that bounds TCP/UDP throughput is an SLM_NET_* knob
 * so a hardware tuning pass edits one place, and any knob can be
 * overridden from the compiler command line (-DSLM_NET_TCP_WND_SEGS=...).
 *
 * Two profiles:
 *
 *   gigabit (Jetson Orin Nano RJ45, QEMU virt): sized for 1 Gb/s up to
 *     ~8 ms RTT. TCP receive window and send buffer 720 segments
 *     (1,051,200 B, >= 1 MiB; 5 ms at 1 Gb/s is 625 KB) with RFC 7323
 *     window scaling (shift 5, up to 2 MB expressible) and timestamps
 *     (RFC 7323 PAWS: at 1 Gb/s the sequence space wraps in ~34 s, less
 *     than 2*MSL; see kernel/net/tcp_paws.h), zero-copy tcp_write (no
 *     single-pbuf flattening inside lwIP), SACK on the receive side.
 *     The receiver frees in-order data at once, so the window costs
 *     pool pbufs only for out-of-order data, capped at
 *     SLM_NET_OOSEQ_MAX_PBUFS so reordering cannot starve RX.
 *     Target from the Linux reference on the same board: >= 847.3
 *     Mbit/s DUT-RX and >= 838.4 Mbit/s DUT-TX with iperf3 (90% of
 *     941.4 / 931.5). QEMU uses it so `make test` exercises it.
 *     Memory: MEM_SIZE 4 MB + 1024 pool pbufs (~1.6 MB) + segment and
 *     pbuf-ref pools (~150 KB): small against 1 GB (QEMU) or 8 GB.
 *
 *   default (Pi 5, x86-64): the pre-#25 values, unchanged, because
 *     neither was re-measured on hardware for #25.
 *
 * The window only helps if the NIC's RX ring can hold what the peer
 * sends between two net_poll() drains; see docs/networking.md
 * "Throughput tuning" for the driver side (ring sizes, offloads).
 */
#if defined(PLATFORM_JETSON_ORIN_NANO) || defined(PLATFORM_QEMU_VIRT)
#define SLM_NET_PROFILE_GIGABIT 1
#else
#define SLM_NET_PROFILE_GIGABIT 0
#endif

#if SLM_NET_PROFILE_GIGABIT
#ifndef SLM_NET_MEM_SIZE
#define SLM_NET_MEM_SIZE            (4 * 1024 * 1024)
#endif
#ifndef SLM_NET_PBUF_POOL_SIZE
#define SLM_NET_PBUF_POOL_SIZE      1024
#endif
#ifndef SLM_NET_TCP_WND_SEGS
#define SLM_NET_TCP_WND_SEGS        720
#endif
#ifndef SLM_NET_TCP_SND_BUF_SEGS
#define SLM_NET_TCP_SND_BUF_SEGS    720
#endif
#ifndef SLM_NET_WND_SCALE
#define SLM_NET_WND_SCALE           5   /* 0 disables RFC 7323 scaling */
#endif
#ifndef SLM_NET_TCP_TIMESTAMPS
#define SLM_NET_TCP_TIMESTAMPS      1
#endif
#ifndef SLM_NET_OOSEQ_MAX_PBUFS
#define SLM_NET_OOSEQ_MAX_PBUFS     768  /* leaves 256 pool pbufs for RX ingress */
#endif
#ifndef SLM_NET_TX_SINGLE_PBUF
#define SLM_NET_TX_SINGLE_PBUF      0
#endif
#ifndef SLM_NET_TCP_SACK_OUT
#define SLM_NET_TCP_SACK_OUT        1
#endif
#else
#ifndef SLM_NET_MEM_SIZE
#define SLM_NET_MEM_SIZE            (256 * 1024)
#endif
#ifndef SLM_NET_PBUF_POOL_SIZE
#define SLM_NET_PBUF_POOL_SIZE      64
#endif
#ifndef SLM_NET_TCP_WND_SEGS
#define SLM_NET_TCP_WND_SEGS        32
#endif
#ifndef SLM_NET_TCP_SND_BUF_SEGS
#define SLM_NET_TCP_SND_BUF_SEGS    32
#endif
#ifndef SLM_NET_WND_SCALE
#define SLM_NET_WND_SCALE           0
#endif
#ifndef SLM_NET_TX_SINGLE_PBUF
#define SLM_NET_TX_SINGLE_PBUF      1
#endif
#ifndef SLM_NET_TCP_SACK_OUT
#define SLM_NET_TCP_SACK_OUT        0
#endif
#ifndef SLM_NET_TCP_TIMESTAMPS
#define SLM_NET_TCP_TIMESTAMPS      0
#endif
#ifndef SLM_NET_OOSEQ_MAX_PBUFS
#define SLM_NET_OOSEQ_MAX_PBUFS     0    /* lwIP default: no cap */
#endif
#endif
#ifndef SLM_NET_TCP_MSS
#define SLM_NET_TCP_MSS             1460
#endif

/* -------------------------------------------------------------------------- */
/* Platform / Architecture                                                     */
/* -------------------------------------------------------------------------- */

/* Single-threaded mode - no OS threading abstraction needed */
#define NO_SYS                      1

/* We handle timeouts ourselves in the main loop */
#define NO_SYS_NO_TIMERS            0

/* Disable threading when NO_SYS=1 */
#define LWIP_NETCONN                0
#define LWIP_SOCKET                 0

/* -------------------------------------------------------------------------- */
/* Memory Configuration                                                        */
/* -------------------------------------------------------------------------- */

/* Use lwIP's internal memory pools, not libc malloc */
#define MEM_LIBC_MALLOC             0
#define MEMP_MEM_MALLOC             0
#define MEMP_MEM_INIT               1  /* Zero-initialize pools at startup */

/* Heap size for variable-length allocations.
 *
 * History:
 *   - 32 KB: original VirtIO-net bringup default (DHCP + ping only).
 *   - 128 KB (PR #439): the RX-stall watchdog caught heap exhaustion
 *     under multi-session telnet + slm-put load. The hot allocations
 *     were per-frame RX pbufs (`pbuf_alloc(PBUF_RAW, len, PBUF_RAM)`)
 *     piling up in TCP receive queues.
 *   - 256 KB (#581): RX-side migrated to PBUF_POOL (see lwip_slm.c —
 *     no longer draws from this heap), so the heap now needs to
 *     cover only TCP send buffers, retransmit-queue segment data,
 *     ARP queue entries, HTTP-client state, and DNS state. With
 *     TCP_WND/TCP_SND_BUF bumped to 32*MSS (~46 KB each), a single
 *     in-progress download holds up to ~100 KB of TCP working set;
 *     256 KB gives comfortable headroom for two concurrent transfers
 *     plus transient TX pbufs without falling back to drops.
 *
 * Tradeoffs: BSS growth is +128 KB (negligible on 4-8 GB hardware
 * targets and fits the 256 MB QEMU x86-64 budget). A fragmented
 * heap walk under SYS_ARCH_PROTECT (PR #435) holds IRQs off
 * proportionally longer; the watchdog will catch IRQ-latency-driven
 * drops if this size grows further. */
#define MEM_SIZE                    SLM_NET_MEM_SIZE  /* 256 KB default, 4 MB gigabit */

/* Memory alignment (8-byte for AArch64) */
#define MEM_ALIGNMENT               8

/* Route the lwIP heap protection through SYS_ARCH_PROTECT (irq_save in
 * sys_arch.c) instead of the sys_mutex_t path. With NO_SYS=1 the
 * sys_mutex_* macros expand to empty no-ops (lwip/sys.h), so the default
 * setting of 0 leaves `mem_malloc/mem_free/mem_trim` completely
 * unprotected — every shell-task lwIP call (cmd_ping → raw_sendto,
 * cmd_telnetd → tcp_listen/tcp_close) races against the net_pump task
 * that drives `tcp_input`, `pbuf_alloc`, and the timer wheel. Setting
 * this to 1 makes lwIP wrap each heap critical section in
 * SYS_ARCH_PROTECT → sys_arch_protect() → irq_save(), which serialises
 * task context against task context AND task against IRQ on the local
 * CPU. Surfaced as `lwIP ASSERT: invalid next ptr at .../mem.c:790`
 * after PR #430 bumped the pbuf and TCP segment pools — bigger pools
 * meant more heap traffic which widened the race window. */
#define LWIP_ALLOW_MEM_FREE_FROM_OTHER_CONTEXT 1

/* Allow sending without copying (zero-copy TX) */
#define LWIP_NETIF_TX_SINGLE_PBUF   SLM_NET_TX_SINGLE_PBUF

/* -------------------------------------------------------------------------- */
/* Buffer Pools (pbuf)                                                         */
/* -------------------------------------------------------------------------- */

/* Number of pbufs in the pool.
 *
 * History:
 *   - 16 → 64 (PR #427): under fast connect/disconnect cycles on
 *     the telnet shell port, lingering TCP TIME_WAIT PCBs each
 *     retain pbufs for retransmit / unACKed segments. With a 16-
 *     pbuf pool the pool saturated after ~8 close-then-reopen
 *     cycles, dropping incoming frames (including ARP requests for
 *     our own IP) at the netif boundary.
 *   - 64 → 128 (during the #581 investigation): bumped to confirm
 *     the post-PR-584 saturation was a leak (peg at 128/128) rather
 *     than a sizing problem.
 *   - 128 → 64 (#581 root cause fixed): the leak — IPv6 frames
 *     escaping `LWIP_HOOK_UNKNOWN_ETH_PROTOCOL = 0` without ever
 *     calling pbuf_free, see this file's hooks section — has been
 *     fixed. Post-fix peak under a 1 GB TCP transfer is bounded by
 *     `TCP_WND/MSS ≈ 32` in-flight segments plus a handful for
 *     ARP/OOSEQ, well under 64. Reverted to keep BSS lean
 *     (64 × 1536 = 96 KB vs. 192 KB at 128). The watchdog's pbuf
 *     pool peak/alloc-err counters (see net_watchdog_get) will
 *     name the wedge if this proves too tight under a future
 *     workload. */
#define PBUF_POOL_SIZE              SLM_NET_PBUF_POOL_SIZE

/* Size of each pbuf in pool (standard Ethernet MTU + headers) */
#define PBUF_POOL_BUFSIZE           1536

/* -------------------------------------------------------------------------- */
/* Protocol Support                                                            */
/* -------------------------------------------------------------------------- */

/* IPv4 support (required) */
#define LWIP_IPV4                   1

/* IPv6 support (disabled for simplicity) */
#define LWIP_IPV6                   0

/* ICMP (ping) support */
#define LWIP_ICMP                   1
#define LWIP_RAW                    1  /* Required for ping implementation */

/* ARP (Address Resolution Protocol) for Ethernet */
#define LWIP_ARP                    1
#define ARP_TABLE_SIZE              10
#define ARP_QUEUEING                1

/* Address Conflict Detection - disabled (requires extra code) */
#define LWIP_ACD                    0

/* DHCP client for automatic IP configuration */
#define LWIP_DHCP                   1
#define DHCP_DOES_ARP_CHECK         0  /* Disable - requires ACD */
#define LWIP_DHCP_DOES_ACD_CHECK    0  /* Disable ACD check in DHCP */

/* TCP support (for future telnet/HTTP) */
#define LWIP_TCP                    1
#define TCP_MSS                     SLM_NET_TCP_MSS
/* Per-connection TCP receive + send window. Both bumped 4*MSS → 32*MSS
 * (5840 → 46720 bytes) for #581: the prior 5.8 KB receive window meant
 * a 1 GB transfer required ~170 K RTTs end-to-end (≥ 170 s on a 1 ms
 * LAN, far worse on real internet paths) regardless of available
 * bandwidth. 46 KB (default profile) is well under lwip's 64 KB
 * unscaled-window cap (the default profile does not enable RFC 7323
 * scaling; the gigabit profile does, below) and saturates a 100 Mb/s link
 * at 4 ms RTT or a 1 Gb/s link at 0.4 ms RTT. Per-connection working
 * set under load is roughly TCP_WND + TCP_SND_BUF ≈ 92 KB; MEM_SIZE
 * was bumped to 256 KB to cover this with headroom for two concurrent
 * transfers. */
#define TCP_WND                     (SLM_NET_TCP_WND_SEGS * TCP_MSS)
#define TCP_SND_BUF                 (SLM_NET_TCP_SND_BUF_SEGS * TCP_MSS)
#if SLM_NET_WND_SCALE > 0
#define LWIP_WND_SCALE              1
#define TCP_RCV_SCALE               SLM_NET_WND_SCALE
#endif
#if SLM_NET_TCP_SACK_OUT
#define LWIP_TCP_SACK_OUT           1
#endif
/* RFC 7323 timestamps: lwIP echoes TSval and, with the SLM-OS patch in
 * tcp_in.c (tcp_paws.h), drops segments that fail PAWS. RTT is still
 * sampled by lwIP's one-segment timer, not from TSecr (RTTM). */
#define LWIP_TCP_TIMESTAMPS         SLM_NET_TCP_TIMESTAMPS
#if SLM_NET_OOSEQ_MAX_PBUFS > 0
#define TCP_OOSEQ_MAX_PBUFS         SLM_NET_OOSEQ_MAX_PBUFS
#endif
/* lwIP's default low-water mark is TCP_SND_BUF / 2, which no longer
 * fits its u16_t type once the send buffer passes 64 KB. The sent
 * callback refills well before the buffer drains, so 16 segments is
 * plenty either way. */
#define TCP_SNDLOWAT                LWIP_MIN(16 * TCP_MSS, TCP_SND_BUF - 1)
/* TCP_SND_QUEUELEN must hold the larger send buffer's worth of
 * pbufs. lwip's recommended setting is (2 * TCP_SND_BUF) / TCP_MSS
 * = 64 for the new TCP_SND_BUF = 32*MSS. 16 → 64. */
#define TCP_SND_QUEUELEN            ((2 * TCP_SND_BUF + TCP_MSS - 1) / TCP_MSS)
/* Zero-copy tcp_write (no TCP_WRITE_FLAG_COPY: iperf3 and bulk send
 * from long-lived buffers) takes one MEMP_PBUF reference per segment;
 * the default of 16 would cap the send queue at 16 segments. */
#define MEMP_NUM_PBUF               TCP_SND_QUEUELEN
/* MEMP_NUM_TCP_PCB is the *total* pool of active TCP PCBs:
 *   - established connections
 *   - half-open SYN_RCVD
 *   - TIME_WAIT after close (default lifetime 2*MSL ≈ 60s)
 *
 * Bumped from 5 to 32 for #427: shell-tcp accepts up to
 * MAX_TCP_SHELL_SESSIONS=16 concurrent telnet sessions, and a fast
 * connect→disconnect cycle leaves each session in TIME_WAIT for ~60s.
 * With the pool at 5, four close cycles in <60s permanently
 * exhausted the table — `tcp_listen` could no longer hand a fresh
 * connection a PCB. 32 = 16 active + 16 TIME_WAIT headroom. */
#define MEMP_NUM_TCP_PCB            32
#define MEMP_NUM_TCP_PCB_LISTEN     8   /* telnetd, telemetry, sshd, iperf3 5201, bulk 5002, spare */
/* TCP segment buffers. Sized to cover the per-connection
 * TCP_SND_QUEUELEN (64) plus headroom for a second concurrent
 * download and the 16 max telnet sessions' steady-state windows.
 * 16 → 64 (PR #427 telnet-pool fix) → 128 (#581: bumped alongside
 * TCP_SND_QUEUELEN so a single 1 GB transfer doesn't starve the
 * telnetd accept path during the transfer's burst window). Each
 * tcp_seg slot is ~32 bytes of BSS, so 128 slots = ~4 KB. */
#define MEMP_NUM_TCP_SEG            (TCP_SND_QUEUELEN + 64)

/* UDP support (for DNS, DHCP) */
#define LWIP_UDP                    1
#define MEMP_NUM_UDP_PCB            8   /* DHCP, DNS, iperf3 data, spare */

/* DNS client */
#define LWIP_DNS                    1

/* altcp layer required by lwIP http_client */
#define LWIP_ALTCP                  1

/* Autoip (link-local addressing) - disabled */
#define LWIP_AUTOIP                 0

/* IGMP (multicast) - disabled */
#define LWIP_IGMP                   0

/* -------------------------------------------------------------------------- */
/* Network Interfaces                                                          */
/* -------------------------------------------------------------------------- */

/* Internet checksum routine (#25): 64-bit-word summing instead of lwIP's
 * 16-bit default; kernel/net/slm_chksum.c. Returns the same host-order,
 * non-inverted sum as lwip_standard_chksum. */
#include "slm_chksum.h"
#define LWIP_CHKSUM                 slm_chksum
/* Word-at-a-time copy for pbuf data (RAM only; the kernel memcpy is
 * byte-wise). kernel/net/slm_chksum.c. */
#define MEMCPY(dst, src, len)       slm_memcpy((dst), (src), (len))
#define SMEMCPY(dst, src, len)      slm_memcpy((dst), (src), (len))

/* TTL of every packet SLM-OS originates (TCP, UDP, ICMP echo replies,
 * raw). lwIP defaults to 255; 64 is what Linux and the BSDs use
 * (RFC 1700 "default TTL" recommendation) and what the Linux reference
 * on the same board sends (#25). */
#define IP_DEFAULT_TTL              64

/* Several network interfaces (#25): on Jetson the onboard RJ45 (eth0)
 * and a USB CDC-ECM adapter (usb0) are both up when present. Naming,
 * DHCP and the default-route policy live in kernel/net/lwip_slm.c;
 * see docs/networking.md "Interfaces and routing". */
#define LWIP_SINGLE_NETIF           0

/* Source-address routing (#25): a reply from a socket bound to one
 * netif's address leaves through that netif, and an unbound send to a
 * subnet two netifs share takes the default-route netif, not whichever
 * netif lwIP added last. Implemented by slm_ip4_route_src(). */
struct netif;
struct ip4_addr;
struct netif *slm_ip4_route_src(const struct ip4_addr *src,
                                const struct ip4_addr *dest);
#define LWIP_HOOK_IP4_ROUTE_SRC(src, dest)  slm_ip4_route_src((src), (dest))

/* Enable netif status/link callbacks */
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1

/* Hostname for DHCP */
#define LWIP_NETIF_HOSTNAME         1

/* Hardware address length (Ethernet = 6) */
#define NETIF_MAX_HWADDR_LEN        6

/* Loopback interface (#1347): `lo`, 127.0.0.1/8, so the test suite's
 * network requirement can make an on-board TCP round trip. NO_SYS:
 * looped frames are queued by netif_loop_output and delivered by
 * netif_poll_all() in net_poll(), under the core lock. The queue is
 * capped so a stuck consumer cannot take the whole heap. */
#define LWIP_HAVE_LOOPIF            1
#define LWIP_NETIF_LOOPBACK         1
#define LWIP_LOOPBACK_MAX_PBUFS     64

/* -------------------------------------------------------------------------- */
/* Checksum Configuration                                                      */
/* -------------------------------------------------------------------------- */

/* The CPU calculates every checksum unless a driver advertises an
 * offload (net_driver.features, NET_DRV_F_*): lwip_slm.c then turns
 * the matching generate/check off for that netif only (#25). */
#define LWIP_CHECKSUM_CTRL_PER_NETIF 1
#define CHECKSUM_GEN_IP             1
#define CHECKSUM_GEN_UDP            1
#define CHECKSUM_GEN_TCP            1
#define CHECKSUM_GEN_ICMP           1
#define CHECKSUM_CHECK_IP           1
#define CHECKSUM_CHECK_UDP          1
#define CHECKSUM_CHECK_TCP          1
#define CHECKSUM_CHECK_ICMP         1

/* -------------------------------------------------------------------------- */
/* Statistics and Debugging                                                    */
/* -------------------------------------------------------------------------- */

/* Enable statistics collection */
#define LWIP_STATS                  1
#define LWIP_STATS_DISPLAY          1

/* Debug output (can be enabled per-module) */
#define LWIP_DEBUG                  0
#define LWIP_DBG_MIN_LEVEL          LWIP_DBG_LEVEL_ALL
#define LWIP_DBG_TYPES_ON           LWIP_DBG_ON

/* Per-module debug (uncomment to enable) */
#if LWIP_DEBUG
#define ETHARP_DEBUG                LWIP_DBG_ON
#define NETIF_DEBUG                 LWIP_DBG_ON
#define PBUF_DEBUG                  LWIP_DBG_OFF
#define ICMP_DEBUG                  LWIP_DBG_ON
#define IP_DEBUG                    LWIP_DBG_ON
#define TCP_DEBUG                   LWIP_DBG_OFF
#define UDP_DEBUG                   LWIP_DBG_OFF
#define DHCP_DEBUG                  LWIP_DBG_ON
#endif

/* -------------------------------------------------------------------------- */
/* Timeouts                                                                    */
/* -------------------------------------------------------------------------- */

/* Number of active timeout handlers */
#define MEMP_NUM_SYS_TIMEOUT        10

/* TCP timer intervals */
#define TCP_TMR_INTERVAL            250
#define TCP_FAST_INTERVAL           250
#define TCP_SLOW_INTERVAL           500

/* -------------------------------------------------------------------------- */
/* Application Hooks                                                           */
/* -------------------------------------------------------------------------- */

/* No application hooks. Specifically: do NOT define
 * LWIP_HOOK_UNKNOWN_ETH_PROTOCOL here. lwIP's ethernet_input does
 * `if (HOOK(p, netif) == ERR_OK) { break; }` — and ERR_OK is 0,
 * which is what an "I don't handle this" stub macro would naturally
 * return. The break exits the switch WITHOUT calling pbuf_free, so
 * every unknown-ethertype frame (IPv6 NDP/RA at 0x86dd is the most
 * common one on a LAN with IPv6-enabled routers) silently leaks
 * its pbuf. Pre-PR-584 this saturated the lwIP heap (RX path used
 * PBUF_RAM); post-PR-584 it saturates the pool. Leaving the macro
 * undefined makes lwIP's `#ifdef LWIP_HOOK_UNKNOWN_ETH_PROTOCOL`
 * branch compile out and the default case falls straight through
 * to free_and_return (#581 follow-up). */

/* -------------------------------------------------------------------------- */
/* Sanity Checks                                                               */
/* -------------------------------------------------------------------------- */

/* Enable internal consistency checks */
/* Every raw-API entry point must run under lwip_core_lock() (#1065).
 * Checked at runtime once net_pump has armed it; see sys_arch.h. */
void lwip_core_assert_locked(void);
#define LWIP_ASSERT_CORE_LOCKED()   lwip_core_assert_locked()

#endif /* LWIPOPTS_H */
