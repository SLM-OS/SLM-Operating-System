/**
 * lwIP Integration for SLM-OS
 *
 * This file bridges the lwIP TCP/IP stack to the VirtIO-Net driver.
 * It provides the net_* API functions and implements the lwIP netif driver.
 */

#include "net.h"
#include "net_driver.h"
#include "usb.h"
#include "cdc_ecm.h"
#include "debug.h"
#include "timer.h"
#include "sched.h"          /* yield() for net_pump fast cadence (#597) */

/* lwIP includes */
#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/timeouts.h"
#include "lwip/icmp.h"
#include "lwip/ip4.h"
#include "lwip/raw.h"
#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"  /* tcp_active_pcbs / tcp_tw_pcbs / tcp_listen_pcbs walk for net_shutdown (#609) */
#include "lwip/stats.h"
#include "lwip/memp.h"

#include "shell_io_tcp.h"
#include "tcp_shell_server.h"
#include "tcp_telemetry_server.h"
#include "admin_telemetry.h"
#include "netif/ethernet.h"
#include "arch/sys_arch.h"

#include <string.h>

/* -------------------------------------------------------------------------- */
/* Driver Registration                                                         */
/* -------------------------------------------------------------------------- */

static const struct net_driver *active_driver;

/*
 * #25 C2 interim switch (C3 replaces it with multi-netif): the RJ45
 * driver registers with net_register_driver_exclusive() after its
 * UEFI-direct boot decision; from then on a later registration (USB
 * CDC-ECM binding on hot-plug from net_poll) is refused and counted,
 * so one netif never changes driver under lwIP.
 */
static const struct net_driver *exclusive_driver;
static uint32_t refused_registrations;

void net_register_driver(const struct net_driver *drv) {
    if (exclusive_driver != NULL && drv != exclusive_driver) {
        refused_registrations++;
        return;
    }
    active_driver = drv;
}

void net_register_driver_exclusive(const struct net_driver *drv) {
    exclusive_driver = drv;
    active_driver = drv;
}

uint32_t net_driver_refused_registrations(void) {
    return refused_registrations;
}

const struct net_driver *net_get_driver(void) {
    return active_driver;
}

/* -------------------------------------------------------------------------- */
/* Network Interface State                                                     */
/* -------------------------------------------------------------------------- */

static struct netif slm_netif;
static bool net_initialized = false;
static bool dhcp_started = false;
/* lwip_init() is documented as one-shot for the lifetime of the
 * process — calling it twice re-initializes pool linked lists that
 * may still hold live entries. `net stop` / `net restart` (#609)
 * needs to bring the netif up and down without re-running it, so
 * track the lwIP-subsystem state separately from the netif state.
 * Initial value false; flipped to true after the very first
 * `net_init()` and never reset. */
static bool lwip_subsystem_initialized = false;
static bool dhcp_requested = false;
static bool last_was_bound = false;

/* Auto-DHCP state (issue #197).
 *
 * `dhcp_start_time` is only meaningful while `dhcp_timeout_armed`
 * is true. Boot-time auto-DHCP can be deferred until link-ready;
 * that path intentionally leaves the timeout disarmed until the DHCP
 * client actually starts so slow USB bring-up does not consume the
 * entire fallback budget before the first DISCOVER is sent.
 */
#ifndef NET_DHCP_TIMEOUT_DEFAULT_MS
#define NET_DHCP_TIMEOUT_DEFAULT_MS  10000
#endif
/* Runtime-adjustable so tests can force the fallback path in seconds
 * rather than waiting the full default. Production callers don't need
 * to touch this. */
static uint32_t dhcp_timeout_ms = NET_DHCP_TIMEOUT_DEFAULT_MS;
static uint32_t dhcp_start_time;
static bool     dhcp_timeout_armed;
static bool     dhcp_fallback_done;
static bool     dhcp_test_force_start_fail;
static uint32_t static_ip_fallback;
static uint32_t static_nm_fallback;
static uint32_t static_gw_fallback;

static bool net_link_is_up(void) {
    return (slm_netif.flags & NETIF_FLAG_LINK_UP) != 0;
}

static int net_start_dhcp_client(const char *reason) {
    if (dhcp_started) {
        return NET_OK;
    }

    if (dhcp_test_force_start_fail) {
        dhcp_test_force_start_fail = false;
        dhcp_requested = false;
        dhcp_started = false;
        dhcp_timeout_armed = false;
        dhcp_fallback_done = false;
        ERROR("Failed to start DHCP client");
        return NET_E_NO_MEM;
    }

    if (dhcp_start(&slm_netif) != ERR_OK) {
        dhcp_requested = false;
        dhcp_started = false;
        dhcp_timeout_armed = false;
        dhcp_fallback_done = false;
        ERROR("Failed to start DHCP client");
        return NET_E_NO_MEM;
    }

    dhcp_requested = true;
    dhcp_started = true;
    dhcp_start_time = sys_now();
    dhcp_timeout_armed = true;
    dhcp_fallback_done = false;
    last_was_bound = false;  /* #201: announce on next BOUND */
    if (reason != NULL) {
        INFO("DHCP client started (%s)", reason);
    } else {
        INFO("DHCP client started");
    }
    return NET_OK;
}

/*
 * Carrier events from drivers (#25, contract in net_driver.h).
 *
 * net_driver_link_event() may run in an IRQ handler on any CPU, so it
 * touches only these atomics. `link_down_latched` records "carrier was
 * seen down" until net_sync_link_state() consumes it; the driver
 * updates its link_status() value before calling, and the sync reads
 * (exchanges) the latch before it reads link_status(), so a down event
 * is either consumed together with a level that reflects it or left
 * latched for the next poll.
 */
static bool     link_down_latched;
static uint32_t link_driver_events;
/* Written only under the lwIP core lock. */
static struct net_link_stats link_stats;
/* Set when DHCP fell back to the static address; the next carrier up
 * restarts DHCP. Cleared by net_set_static_ip() and net_enable_dhcp(). */
static bool dhcp_retry_on_carrier;

void net_driver_link_event(bool up) {
    __atomic_fetch_add(&link_driver_events, 1u, __ATOMIC_RELAXED);
    if (!up) {
        __atomic_store_n(&link_down_latched, true, __ATOMIC_RELEASE);
    }
}

int net_get_link_stats(struct net_link_stats *out) {
    if (out == NULL) {
        return NET_E_INVAL;
    }
    sys_prot_t lev = lwip_core_lock();
    *out = link_stats;
    lwip_core_unlock(lev);
    out->driver_events = __atomic_load_n(&link_driver_events, __ATOMIC_RELAXED);
    return 0;
}

/* Core lock held. */
static void net_link_went_down(void) {
    if (dhcp_requested && dhcp_started &&
        !dhcp_supplied_address(&slm_netif)) {
        /*
         * Mid-discovery link drop: stop lwIP's DHCP state machine
         * and pause the fallback timer entirely while carrier is
         * down. When the link comes back, net_start_dhcp_client()
         * restarts DHCP with a fresh deadline instead of letting
         * the old timeout expire during the outage.
         */
        dhcp_stop(&slm_netif);
        dhcp_started = false;
        dhcp_start_time = 0;
        dhcp_timeout_armed = false;
        INFO("DHCP paused waiting for link restore");
    }
    netif_set_link_down(&slm_netif);
    link_stats.down_transitions++;
    link_stats.last_change_ms = sys_now();
    INFO("Network link down");
}

/* Core lock held. netif_set_link_up() makes lwIP re-confirm a bound
 * lease (DHCP REBOOT) and restart a discovery already running. */
static void net_link_went_up(void) {
    netif_set_link_up(&slm_netif);
    link_stats.up_transitions++;
    link_stats.last_change_ms = sys_now();
    INFO("Network link up");
    if (dhcp_retry_on_carrier && !dhcp_requested) {
        dhcp_retry_on_carrier = false;
        dhcp_requested = true;
        dhcp_fallback_done = false;
        if (net_start_dhcp_client("carrier restored after DHCP fallback") == NET_OK) {
            link_stats.dhcp_carrier_restarts++;
        }
    } else if (dhcp_requested && !dhcp_started) {
        (void)net_start_dhcp_client("after link-ready");
    } else if (dhcp_requested && dhcp_started) {
        /*
         * lwIP is now re-confirming a bound lease (REBOOTING) or
         * restarting discovery, and dhcp_supplied_address() reads false
         * until it is done. Without a fresh budget the fallback check
         * would measure from the original dhcp_start(), long expired
         * for a lease held a while, and drop a valid lease for the
         * static address on the first poll after the flap.
         */
        dhcp_start_time = sys_now();
        dhcp_timeout_armed = true;
    }
}

static void net_sync_link_state(void) {
    if (!net_initialized || active_driver == NULL || active_driver->link_status == NULL) {
        return;
    }

    bool down_seen = __atomic_exchange_n(&link_down_latched, false, __ATOMIC_ACQ_REL);
    bool driver_link_up = active_driver->link_status();
    bool lwip_link_up = net_link_is_up();

    if (driver_link_up != lwip_link_up) {
        if (driver_link_up) {
            net_link_went_up();
        } else {
            net_link_went_down();
        }
        return;
    }

    if (driver_link_up && down_seen) {
        /* Carrier dropped and returned between two polls: replay it. */
        link_stats.bounces_replayed++;
        net_link_went_down();
        net_link_went_up();
    }
}

void net_set_dhcp_timeout_ms(uint32_t ms) {
    /* Accept any value including 0 — tests use 0 to trigger fallback
     * immediately on the next check. Production callers should use
     * a reasonable value; 0 disables the wait entirely. */
    dhcp_timeout_ms = ms;
}

uint32_t net_get_dhcp_timeout_ms(void) {
    return dhcp_timeout_ms;
}

void net_test_force_boot_deferred_dhcp(void) {
    dhcp_requested = true;
    dhcp_started = false;
    dhcp_timeout_armed = false;
    dhcp_fallback_done = false;
    dhcp_retry_on_carrier = false;
    dhcp_start_time = 0;
}

void net_test_force_dhcp_start_fail(void) {
    dhcp_test_force_start_fail = true;
}

/*
 * Check whether DHCP has exceeded its bind timeout and fall back to
 * the static IP if so. Called from net_poll() once per poll; also
 * callable directly from tests that want to deterministically
 * trigger fallback without racing the recv path. Returns 1 if the
 * fallback fired, 0 if no action was taken.
 */
int net_dhcp_check_timeout(void) {
    if (!dhcp_requested || dhcp_fallback_done || !dhcp_timeout_armed) {
        return 0;
    }
    if (dhcp_supplied_address(&slm_netif)) {
        return 0;
    }

    uint32_t elapsed = sys_now() - dhcp_start_time;
    if (elapsed < dhcp_timeout_ms) {
        return 0;
    }

    WARN("DHCP timeout after %u ms; falling back to static IP", elapsed);
    if (dhcp_started) {
        dhcp_stop(&slm_netif);
    }
    dhcp_requested = false;
    dhcp_started = false;
    dhcp_timeout_armed = false;
    dhcp_fallback_done = true;
    dhcp_retry_on_carrier = true;  /* #25: retry DHCP on the next carrier up */
    ip4_addr_t ip, nm, gw;
    ip.addr = static_ip_fallback;
    nm.addr = static_nm_fallback;
    gw.addr = static_gw_fallback;
    netif_set_addr(&slm_netif, &ip, &nm, &gw);
    return 1;
}

/* Receive buffer for packet processing */
static uint8_t rx_packet_buf[1518];

/* Ping state */
static struct {
    ping_callback_t callback;
    void *user;
    uint16_t seq;
    uint32_t addr;
    uint32_t send_time;
    bool pending;
} ping_state;

/* Statistics */
static struct net_stats net_statistics;

/* -------------------------------------------------------------------------- */
/* RX-stall watchdog                                                           */
/* -------------------------------------------------------------------------- */

/* Default stall threshold. The original 10 s value (PR #439) was set
 * for the multi-session telnet + slm-put workload where TX is active
 * and an RX gap that long signalled heap exhaustion or a driver wedge.
 * Empirically that's too tight on a quiet listener: a Jetson on a
 * lab Ethernet sitting idle (e.g. `telemetry server start` with no
 * client connected) commonly goes 15-60 s between unicast packets,
 * and the WARN spam buried real signal during demos.
 *
 * Bumped to 60 s — still detects all four target failure modes
 * (pbuf pool out, TCP PCB out, heap out, driver wedge), just with a
 * one-minute delay instead of ten seconds. None of those modes
 * recover on their own, so the longer detection window doesn't
 * change the diagnostic outcome.
 *
 * For tighter bounds during stress tests, override at the call site
 * via `net_watchdog_set_threshold_ms()`. The minimum is still 100 ms.
 *
 * A direction-aware watchdog (only count idle when there's recent TX
 * or an open TCP connection) would eliminate the false positive
 * entirely without changing the threshold; tracked separately as a
 * follow-up. */
#ifndef NET_RX_STALL_THRESHOLD_MS
#define NET_RX_STALL_THRESHOLD_MS  60000u
#endif

/* Minimum override threshold. Prevents a misconfigured test from
 * setting threshold=0 and turning the watchdog into a log spammer. */
#define NET_RX_STALL_THRESHOLD_MIN_MS  100u

static uint32_t  rx_watchdog_threshold_ms  = NET_RX_STALL_THRESHOLD_MS;
static uint32_t  rx_watchdog_last_rx_ms    = 0;
static bool      rx_watchdog_seen_first_rx = false;
static bool      rx_watchdog_alarmed       = false;
static uint32_t  rx_watchdog_stall_events  = 0;
static uint32_t  rx_watchdog_recovery_events = 0;

static void net_watchdog_note_rx(void) {
    rx_watchdog_last_rx_ms = sys_now();
    rx_watchdog_seen_first_rx = true;
    if (rx_watchdog_alarmed) {
        rx_watchdog_alarmed = false;
        rx_watchdog_recovery_events++;
        /* One INFO line per stall→recovery edge. Bounded under the
         * tested workload (10 cycles on the hardware verification
         * pass produced 10 lines, paired with their stall WARNs).
         * If a future failure mode causes flapping at hundreds of
         * Hz, this could fight for UART bandwidth — gate behind a
         * rate-limit then. Today the spam ceiling is "one line per
         * threshold-ms while the network is marginal", which is
         * the right diagnostic granularity. */
        INFO("net: RX recovered after stall (rx_packets=%llu)",
             (unsigned long long)net_statistics.rx_packets);
    }
}

void net_watchdog_set_threshold_ms(uint32_t ms) {
    if (ms == 0) {
        rx_watchdog_threshold_ms = NET_RX_STALL_THRESHOLD_MS;
        return;
    }
    if (ms < NET_RX_STALL_THRESHOLD_MIN_MS) {
        ms = NET_RX_STALL_THRESHOLD_MIN_MS;
    }
    rx_watchdog_threshold_ms = ms;
}

/*
 * Diagnostic snapshot. Each individual field is read with a
 * single-copy-atomic load (naturally aligned uint32 / uint64 on
 * AArch64 and x86-64), but the snapshot as a *whole* is not
 * transactional — a caller on a different CPU can observe an
 * intermediate writer state (e.g. `alarmed` already cleared but
 * `recovery_events` not yet incremented). That's intentional:
 * nothing branches on this snapshot, it's only displayed by
 * `netstat` and published by the M3 telemetry feed. If a future
 * caller needs a transactional view, wrap the body in
 * SYS_ARCH_PROTECT to serialise against the writer in net_poll.
 */
void net_watchdog_get(struct net_watchdog_snapshot *out) {
    if (!out) return;

    uint32_t now = sys_now();
    uint32_t since = rx_watchdog_seen_first_rx
                     ? (uint32_t)(now - rx_watchdog_last_rx_ms)
                     : 0u;

    out->armed                = rx_watchdog_seen_first_rx && net_link_is_up();
    out->alarmed              = rx_watchdog_alarmed;
    out->ms_since_last_rx     = since;
    out->stall_threshold_ms   = rx_watchdog_threshold_ms;
    out->rx_packets           = net_statistics.rx_packets;
    out->rx_dropped           = net_statistics.rx_dropped;
    out->rx_no_buffers        = net_statistics.rx_no_buffers;
    out->stall_events         = rx_watchdog_stall_events;
    out->recovery_events      = rx_watchdog_recovery_events;

    /* `lwip_stats.memp[i]` slots are NULL until `memp_init` runs as
     * part of `lwip_init`. The watchdog snapshot must work on a fresh
     * boot too — a unit test that calls net_watchdog_get before
     * net_init must not data-abort. Treat NULL as "0/0". */
#if MEMP_STATS
    if (lwip_stats.memp[MEMP_PBUF_POOL] != NULL) {
        out->pbuf_pool_used  = (uint16_t)lwip_stats.memp[MEMP_PBUF_POOL]->used;
        out->pbuf_pool_avail = (uint16_t)lwip_stats.memp[MEMP_PBUF_POOL]->avail;
        out->pbuf_pool_peak  = (uint16_t)lwip_stats.memp[MEMP_PBUF_POOL]->max;
        out->pbuf_pool_err   = (uint32_t)lwip_stats.memp[MEMP_PBUF_POOL]->err;
    } else {
        out->pbuf_pool_used  = 0;
        out->pbuf_pool_avail = 0;
        out->pbuf_pool_peak  = 0;
        out->pbuf_pool_err   = 0;
    }
    if (lwip_stats.memp[MEMP_TCP_PCB] != NULL) {
        out->tcp_pcb_used  = (uint16_t)lwip_stats.memp[MEMP_TCP_PCB]->used;
        out->tcp_pcb_avail = (uint16_t)lwip_stats.memp[MEMP_TCP_PCB]->avail;
    } else {
        out->tcp_pcb_used  = 0;
        out->tcp_pcb_avail = 0;
    }
#else
    out->pbuf_pool_used  = 0;
    out->pbuf_pool_avail = 0;
    out->pbuf_pool_peak  = 0;
    out->pbuf_pool_err   = 0;
    out->tcp_pcb_used    = 0;
    out->tcp_pcb_avail   = 0;
#endif
#if MEM_STATS
    out->heap_used      = (uint32_t)lwip_stats.mem.used;
    out->heap_used_peak = (uint32_t)lwip_stats.mem.max;
    out->heap_avail     = (uint32_t)lwip_stats.mem.avail;
#else
    out->heap_used      = 0;
    out->heap_used_peak = 0;
    out->heap_avail     = 0;
#endif
}

/* Called from net_poll(). Cheap when not alarmed. */
static void net_watchdog_check(void) {
    /* Don't fire before we've ever seen RX (boot-time link bring-up
     * has its own DHCP timeout machinery). Don't fire while link is
     * down — no RX is expected. */
    if (!rx_watchdog_seen_first_rx) return;
    if (!net_link_is_up()) return;
    if (rx_watchdog_alarmed) return;

    uint32_t since = (uint32_t)(sys_now() - rx_watchdog_last_rx_ms);
    if (since < rx_watchdog_threshold_ms) return;

    rx_watchdog_alarmed = true;
    rx_watchdog_stall_events++;

    struct net_watchdog_snapshot snap;
    net_watchdog_get(&snap);

    /* One-shot dump — `net_watchdog_note_rx` clears `alarmed` and
     * logs the recovery line if traffic resumes. */
    WARN("net: RX stalled (link up, %u ms idle, threshold %u ms)",
         (unsigned)snap.ms_since_last_rx,
         (unsigned)snap.stall_threshold_ms);
    WARN("net:   rx_packets=%llu dropped=%llu no_buffers=%llu",
         (unsigned long long)snap.rx_packets,
         (unsigned long long)snap.rx_dropped,
         (unsigned long long)snap.rx_no_buffers);
    WARN("net:   pbuf_pool=%u/%u (peak %u, err %u) tcp_pcb=%u/%u heap=%u/%u",
         (unsigned)snap.pbuf_pool_used, (unsigned)snap.pbuf_pool_avail,
         (unsigned)snap.pbuf_pool_peak, (unsigned)snap.pbuf_pool_err,
         (unsigned)snap.tcp_pcb_used,   (unsigned)snap.tcp_pcb_avail,
         (unsigned)snap.heap_used,      (unsigned)snap.heap_avail);
}

/* -------------------------------------------------------------------------- */
/* Network Interface (netif) Driver                                            */
/* -------------------------------------------------------------------------- */

/**
 * Send a packet via the network interface
 */
static err_t slm_netif_output(struct netif *netif, struct pbuf *p) {
    (void)netif;

    if (!p) {
        return ERR_ARG;
    }

    /* For simple case, assume single pbuf (or copy to contiguous buffer) */
    uint8_t tx_buf[1518];
    uint16_t len = 0;

    for (struct pbuf *q = p; q != NULL; q = q->next) {
        if (len + q->len > sizeof(tx_buf)) {
            net_statistics.tx_errors++;
            return ERR_BUF;
        }
        memcpy(tx_buf + len, q->payload, q->len);
        len += q->len;
    }

    int ret = active_driver->send(tx_buf, len);
    if (ret < 0) {
        net_statistics.tx_errors++;
        return ERR_IF;
    }

    net_statistics.tx_packets++;
    net_statistics.tx_bytes += len;
    return ERR_OK;
}

/*
 * DHCP bind announcer (issue #201).
 *
 * Prints a one-line INFO whenever dhcp_supplied_address() transitions
 * false → true, so the user sees the DHCP-acquired IP without having
 * to run ifconfig. Originally tried via netif_set_status_callback,
 * but lwIP's netif_do_set_ipaddr skips the callback when the new IP
 * equals the existing one — QEMU SLIRP typically hands out 10.0.2.15
 * which matches the configured static default, so the callback never fired on
 * bind under QEMU. Polling from net_poll() is race-free regardless
 * of whether the IP actually changed.
 */
/* Mutated only from net_poll() context (single-caller today). If a
 * future multi-CPU RX dispatch adds a second poll caller, the
 * false→true edge detection becomes racy — either serialise the
 * callers or convert to _Atomic + CAS. */
static uint32_t dhcp_bind_count = 0;

static void net_check_dhcp_bind_transition(void) {
    bool bound_now = dhcp_supplied_address(&slm_netif) != 0;
    if (bound_now && !last_was_bound) {
        char ip[16], gw[16], nm[16];
        net_ip_to_str(slm_netif.ip_addr.addr, ip);
        net_ip_to_str(slm_netif.gw.addr,      gw);
        net_ip_to_str(slm_netif.netmask.addr, nm);
        INFO("DHCP bound: IP=%s GW=%s Mask=%s", ip, gw, nm);
        dhcp_bind_count++;
    }
    last_was_bound = bound_now;
}

uint32_t net_get_dhcp_bind_count(void) {
    return dhcp_bind_count;
}

/**
 * Initialize the network interface
 */
static err_t slm_netif_init(struct netif *netif) {
    /* Get MAC address from network driver */
    active_driver->get_mac(netif->hwaddr);
    netif->hwaddr_len = 6;

    /* Set interface name */
    netif->name[0] = 's';
    netif->name[1] = 'l';

    /* Set MTU */
    netif->mtu = 1500;

    /* Set flags */
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP |
                   NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;

    /* Link is up if driver reports it */
    if (active_driver->link_status()) {
        netif->flags |= NETIF_FLAG_LINK_UP;
    }

    /* Set output function */
    netif->output = etharp_output;
    netif->linkoutput = slm_netif_output;

    INFO("Network interface initialized: sl0");
    INFO("  MAC: %02x:%02x:%02x:%02x:%02x:%02x",
         netif->hwaddr[0], netif->hwaddr[1], netif->hwaddr[2],
         netif->hwaddr[3], netif->hwaddr[4], netif->hwaddr[5]);

    return ERR_OK;
}

/* -------------------------------------------------------------------------- */
/* Ping Implementation                                                         */
/* -------------------------------------------------------------------------- */

/* Raw PCB for receiving ICMP replies */
static struct raw_pcb *ping_pcb = NULL;

/**
 * ICMP echo reply callback
 */
static u8_t ping_recv(void *arg, struct raw_pcb *pcb, struct pbuf *p,
                      const ip_addr_t *addr) {
    (void)arg;
    (void)pcb;
    LWIP_UNUSED_ARG(addr);

    if (!ping_state.pending) {
        return 0;  /* Not expecting a reply */
    }

    /* raw_recv() delivers the IPv4 header in front of the ICMP payload.
     * Remove it before examining the echo-reply header, then restore it
     * if the packet is not ours so the rest of lwIP sees the original pbuf.
     */
    if (p->tot_len >= sizeof(struct ip_hdr) + 8) {
        struct ip_hdr *ip = (struct ip_hdr *)p->payload;
        uint16_t ip_hlen = (uint16_t)(IPH_HL(ip) * 4);

        if (p->tot_len >= ip_hlen + 8 && pbuf_remove_header(p, ip_hlen) == 0) {
            uint8_t *icmp = (uint8_t *)p->payload;
            uint8_t type = icmp[0];
            uint16_t seq = (uint16_t)((uint16_t)icmp[6] << 8) | icmp[7];

            if (type == 0 && seq == ping_state.seq) {
                uint32_t now = sys_now();
                uint32_t rtt = now - ping_state.send_time;

                if (ping_state.callback) {
                    ping_state.callback(seq, ping_state.addr, rtt, true,
                                        ping_state.user);
                }

                ping_state.pending = false;
                pbuf_free(p);
                return 1;  /* Packet consumed */
            }

            pbuf_add_header(p, ip_hlen);
        }
    }

    return 0;  /* Not our packet */
}

/* -------------------------------------------------------------------------- */
/* Public API Implementation                                                   */
/* -------------------------------------------------------------------------- */

int net_init(void) {
    if (net_initialized) {
        return 0;
    }

    INFO("Initializing network subsystem...");

    /* Initialize the registered network driver */
    if (!active_driver) {
        ERROR("No network driver registered");
        return NET_E_NO_DRIVER;
    }
    /* The driver's init() can fail for several reasons — device not
     * present, feature negotiation rejected, MMIO map fault, OOM on
     * virtqueue ring allocation. The current net_driver contract
     * collapses all of these into `-1`, so the specific cause can't
     * be distinguished here. Return NET_E_GENERIC rather than
     * guessing NO_DEVICE; if the driver contract is ever extended to
     * propagate specific codes, this site should thread them through. */
    if (active_driver->init() < 0) {
        ERROR("Failed to initialize network driver: %s", active_driver->name);
        return NET_E_GENERIC;
    }

    /* Initialize lwIP — exactly once per boot. lwIP's pool init
     * (memp_init, pbuf_init, etc.) sets pool free-list heads from
     * static storage; running it twice would orphan any allocations
     * that survived the prior teardown (DHCP-bound state, ARP
     * entries, etc.) and confuse pool accounting. The netif setup
     * below is re-runnable; the lwIP subsystem init is not. */
    /* lwIP state from here to net_initialized is touched under the
     * core lock (#1065): a re-init after net_shutdown runs from the
     * shell while net_pump is alive. The driver init above stays
     * outside — it can be slow and touches no lwIP state. */
    sys_prot_t init_lev = lwip_core_lock();

    if (!lwip_subsystem_initialized) {
        lwip_init();
        lwip_subsystem_initialized = true;
        INFO("lwIP %s initialized", LWIP_VERSION_STRING);
    } else {
        INFO("lwIP subsystem already initialized — re-attaching netif only");
    }

    /* Set up default IP configuration (will be overridden by DHCP) */
    ip4_addr_t ipaddr, netmask, gateway;
    IP4_ADDR(&ipaddr, 10, 0, 2, 15);     /* QEMU user-mode default guest IP */
    IP4_ADDR(&netmask, 255, 255, 255, 0);
    IP4_ADDR(&gateway, 10, 0, 2, 2);     /* QEMU user-mode gateway */

    /* Add network interface. netif_add() returns NULL on OOM in
     * the netif pool, but also on init-callback failure or internal
     * lwIP state errors — same broad-failure-to-specific-code
     * mismatch as the driver init above. */
    if (netif_add(&slm_netif, &ipaddr, &netmask, &gateway, NULL,
                  slm_netif_init, ethernet_input) == NULL) {
        lwip_core_unlock(init_lev);
        ERROR("Failed to add network interface");
        return NET_E_GENERIC;
    }

    /* Set as default interface */
    netif_set_default(&slm_netif);
    netif_set_up(&slm_netif);

    /* Create raw PCB for ping replies */
    ping_pcb = raw_new(IP_PROTO_ICMP);
    if (ping_pcb) {
        raw_recv(ping_pcb, ping_recv, NULL);
        raw_bind(ping_pcb, IP_ADDR_ANY);
    }

    /* Remember static fallback IP for DHCP timeout recovery */
    static_ip_fallback = ipaddr.addr;
    static_nm_fallback = netmask.addr;
    static_gw_fallback = gateway.addr;

    net_initialized = true;
    lwip_core_unlock(init_lev);

    /* Log initial configuration */
    char ip_str[16], gw_str[16], nm_str[16];
    net_ip_to_str(ipaddr.addr, ip_str);
    net_ip_to_str(gateway.addr, gw_str);
    net_ip_to_str(netmask.addr, nm_str);
    INFO("Network configured: IP=%s GW=%s Mask=%s", ip_str, gw_str, nm_str);

    /* Auto-start DHCP at boot (issue #197).
     *
     * Gated on NET_DHCP_AT_BOOT (CMake option, default ON). Non-blocking:
     * lwIP runs the DHCP DISCOVER/OFFER/REQUEST/ACK handshake in the
     * background as long as net_poll() is called regularly. If no DHCP
     * server answers within NET_DHCP_TIMEOUT_MS, net_poll() falls back
     * to the static IP configured above. */
#if defined(NET_DHCP_AT_BOOT)
    /* net_initialized flipped true above, so net_pump may already be
     * processing lwIP between our statements — dhcp_start needs the
     * core lock from here on. */
    {
        sys_prot_t lev = lwip_core_lock();
        dhcp_requested = true;
        dhcp_timeout_armed = false;
        dhcp_fallback_done = false;
        if (net_link_is_up()) {
            if (net_start_dhcp_client("at boot") == NET_OK) {
                INFO("DHCP auto-start armed (timeout %u ms)", dhcp_timeout_ms);
            }
        } else {
            INFO("DHCP auto-start deferred until link-ready (timeout %u ms)",
                 dhcp_timeout_ms);
        }
        lwip_core_unlock(lev);
    }
#endif

    return 0;
}

/*
 * Walk a `struct tcp_pcb` list (tcp_active_pcbs / tcp_tw_pcbs) and
 * tcp_abort each entry. Captures `next` before each abort because
 * tcp_abort frees the pcb synchronously, so dereffing pcb->next
 * after the call would touch freed memory. The TCP listen list
 * uses a different pcb type and a different close fn, so it stays
 * inline at the caller rather than sharing this helper.
 */
static void abort_tcp_pcb_list(struct tcp_pcb *head)
{
    struct tcp_pcb *pcb = head;
    while (pcb != NULL) {
        struct tcp_pcb *next = pcb->next;
        tcp_abort(pcb);
        pcb = next;
    }
}

/*
 * Tear down the network subsystem so it can be re-initialized
 * without rebooting (#609). Inverse of `net_init` for everything
 * except the one-shot `lwip_init()` call (which would re-initialize
 * pool linked lists that may still hold live entries — see
 * `lwip_subsystem_initialized` doc comment).
 *
 * Use case: the TCP/lwIP stack has wedged (RX-stall watchdog
 * ALARMED, pbuf pool stuck, telnet sessions unresponsive) and the
 * operator wants to recover without losing in-memory state
 * (mounted GGUF, registered models, the LFS RAM disk).
 *
 * Sequence (mirror of net_init in reverse):
 *
 *   1. dhcp_release_and_stop — return the lease so the server
 *      doesn't think we still hold the IP. Best-effort: if the
 *      DHCP server is gone or the link is down the RELEASE packet
 *      may not be acknowledged, but lwIP frees its DHCP state
 *      either way.
 *   2. tcp_abort on every active PCB — listen sockets stop
 *      accepting, in-flight connections get a RST. This unblocks
 *      pool slots held by unacked TX queues. Walks `tcp_active_pcbs`,
 *      `tcp_listen_pcbs`, and `tcp_tw_pcbs`.
 *   3. raw_remove the ping PCB.
 *   4. netif_set_down + netif_remove — stops further frame dispatch
 *      from `slm_netif.input`. Driver continues to receive but
 *      net_poll's RX loop short-circuits on `!net_initialized`.
 *   5. Reset RX-stall watchdog state and counters — `netstat` will
 *      show a clean baseline after the next `net start`.
 *   6. Clear `net_initialized` so `net_is_up()` returns false and
 *      shell commands gate appropriately.
 *
 * Caveats:
 *
 *   - Calling this from a TCP shell session aborts that session's
 *     own PCB, killing the caller. The shell command warns about
 *     this; recovery from a wedged stack should be initiated from
 *     serial console.
 *   - The driver's RX/TX rings are not reset. Frames keep arriving
 *     at the driver but get dropped at the lwIP boundary (no netif
 *     to dispatch to). On `net start` traffic resumes; the driver's
 *     ring drains naturally.
 *   - lwIP's mem and memp pools are not re-initialized. Any
 *     allocations not freed by the PCB walk above survive the
 *     teardown — this is intentional, the typical wedge mode is
 *     "TCP state holds pool slots", which the abort walk releases.
 *     If the wedge is in the heap-allocator state itself (mem.c
 *     free-list corruption, e.g.), only a kexec recovers.
 *
 * Returns 0 on success. Failure modes are limited to "not
 * currently initialized" (also returns 0; idempotent).
 */
int net_shutdown(void) {
    if (!net_initialized) {
        return 0;
    }

    INFO("Shutting down network subsystem...");

    /* Steps 1-4 all mutate lwIP core state from task context; hold
     * the core lock so net_pump can't run tcp input/timers against
     * pcbs mid-teardown. The nested stop calls in step 2a take the
     * (nestable) lock again — harmless. */
    sys_prot_t lev = lwip_core_lock();

    /* 1. DHCP release. dhcp_release_and_stop on a netif that never
     * ran DHCP is a no-op in lwIP, so this is safe even when the
     * link came up via the static fallback path. */
    if (dhcp_started) {
        dhcp_release_and_stop(&slm_netif);
        dhcp_started = false;
        dhcp_requested = false;
        dhcp_timeout_armed = false;
        dhcp_fallback_done = false;
        last_was_bound = false;
    }
    dhcp_retry_on_carrier = false;  /* #25: no DHCP restart on carrier across a shutdown */

    /* 2a. Stop in-tree listen-pcb owners FIRST so they nullify their
     *     own static `listen_pcb` pointers before lwIP frees the
     *     underlying memory. Skipping this step left a use-after-
     *     free trap: net_shutdown closed the listen pcb via the
     *     direct walk below, but tcp_shell_server / tcp_telemetry_server
     *     each kept their cached pointers, and the next `telnetd start`
     *     /  `telemetry start` hit `if (listen_pcb)` early-return on
     *     the dangling pointer, then a subsequent `stop` corrupted the
     *     MEMP_TCP_PCB_LISTEN free list, then the next `start` tripped
     *     `tcp_free: LISTEN` deep in lwIP. Each stop fn here is
     *     idempotent — a no-op when the listener wasn't running.
     *
     *     NB: any new in-tree listen-pcb owner must be added here too;
     *     the listen-pcb walk in step 2b is a defense-in-depth net,
     *     not a substitute. */
    tcp_shell_server_stop();
    tcp_telemetry_server_stop();

    /* 2b. Abort all TCP PCBs. Walks each of lwIP's three lists in
     * turn. The active + tw lists hold `struct tcp_pcb *` and use
     * tcp_abort (sends RST + frees synchronously). Listen pcbs are
     * the separate `struct tcp_pcb_listen` type and use tcp_close
     * (for LISTEN state, lwIP's tcp_close just unbinds + frees the
     * listen-pool slot — there's no connection to close). All three
     * variants capture next BEFORE the close to avoid dereffing a
     * freed pcb. After step 2a the listen list is normally empty;
     * this walk only catches strays. */
    abort_tcp_pcb_list(tcp_active_pcbs);
    abort_tcp_pcb_list(tcp_tw_pcbs);
    {
        struct tcp_pcb_listen *pcb = tcp_listen_pcbs.listen_pcbs;
        while (pcb != NULL) {
            struct tcp_pcb_listen *next = pcb->next;
            tcp_close((struct tcp_pcb *)pcb);
            pcb = next;
        }
    }

    /* 3. Drop the ping raw_pcb. raw_remove unlinks from the raw
     * list and frees; the test for NULL guards against a partial
     * init that didn't allocate it (raw_new returns NULL on memp
     * exhaustion at boot). */
    if (ping_pcb != NULL) {
        raw_remove(ping_pcb);
        ping_pcb = NULL;
    }

    /* 4. Bring the netif down and unregister. netif_remove unlinks
     * from the netif list; subsequent ARP / IP traffic is
     * silently dropped. `slm_netif` itself is static storage and
     * remains valid for re-add on the next net_init. */
    netif_set_down(&slm_netif);
    netif_remove(&slm_netif);

    lwip_core_unlock(lev);

    /* 5. Reset the RX-stall watchdog so `netstat` doesn't show
     * stale ALARMED state from before the shutdown. The counters
     * (stalls/recoveries) reset too — they're only meaningful
     * within a single up→down→up window and a fresh start gets
     * a clean slate. */
    rx_watchdog_seen_first_rx     = false;
    rx_watchdog_alarmed           = false;
    rx_watchdog_last_rx_ms        = 0;
    rx_watchdog_stall_events      = 0;
    rx_watchdog_recovery_events   = 0;

    net_initialized = false;
    INFO("Network subsystem shut down");
    return 0;
}

/*
 * Submit a single Ethernet frame to the lwIP stack as if it had been
 * read from the active driver's recv(). Allocates a pbuf chain from
 * PBUF_POOL, copies via pbuf_take (handles chained slots correctly
 * for frames > PBUF_POOL_BUFSIZE), updates RX statistics, and routes
 * through slm_netif.input.
 *
 * Extracted from net_poll's RX drain loop in PR #614 follow-up so
 * the test-only injector (`net_test_inject_rx_frame`) shares the
 * exact same allocation + take + input sequence as production. A
 * future regression that changes pbuf_take back to a contiguous
 * memcpy (the #581 root cause) would silently truncate frames at
 * 1536 bytes in BOTH the production path and the test injector;
 * the chained-pbuf regression test in test_net.c then fires.
 *
 * Returns the bytes input on success (== len), or -1 on any failure
 * (pool exhausted, take failed, netif input rejected). The
 * statistics counter `rx_dropped` is incremented on each failure
 * mode, mirroring the prior inline behavior.
 */
int net_input_frame_into_stack(const uint8_t *frame, size_t len)
{
    /* Core lock held across alloc + input: tcp callbacks fired from
     * slm_netif.input (on_accept, on_tcp_recv) mutate pcb state that
     * task-context tcp_write/tcp_output callers touch under the same
     * lock — see kernel/net/sys_arch.c's locking-rule block. */
    sys_prot_t lev = lwip_core_lock();
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
    if (!p) {
        net_statistics.rx_dropped++;
        lwip_core_unlock(lev);
        return -1;
    }
    if (pbuf_take(p, frame, (u16_t)len) != ERR_OK) {
        pbuf_free(p);
        net_statistics.rx_dropped++;
        lwip_core_unlock(lev);
        return -1;
    }
    net_statistics.rx_packets++;
    net_statistics.rx_bytes += len;

    /* Watchdog liveness ping. Note here (after pbuf_alloc +
     * pbuf_take succeeded) rather than after slm_netif.input()
     * because "received a frame at the netif boundary" is the
     * right granularity — even a frame the IP stack drops
     * indicates the driver / USB / lwIP-pool path is alive. */
    net_watchdog_note_rx();

    /* Pass to lwIP. ethernet_input either consumes the pbuf
     * (returning ERR_OK after dispatching to ip4_input or
     * etharp_input) or frees it via free_and_return; the only
     * case we still need to free is when input() returns a
     * non-OK code. */
    if (slm_netif.input(p, &slm_netif) != ERR_OK) {
        pbuf_free(p);
        net_statistics.rx_dropped++;
        lwip_core_unlock(lev);
        return -1;
    }
    lwip_core_unlock(lev);
    return (int)len;
}

/*
 * Test-only RX injector. Bypasses the active_driver->recv path and
 * its `rx_packet_buf` size cap (1518 B) so tests can drive the lwIP
 * stack with arbitrary-length frames — specifically frames > the
 * lwIP PBUF_POOL_BUFSIZE = 1536 B threshold that exercises the
 * chained-pbuf assembly logic the #581 fix put in place.
 *
 * Identical processing to the production net_poll loop because both
 * call `net_input_frame_into_stack`. A regression in the inner
 * pbuf_take logic affects the test the same way it affects
 * production.
 *
 * Production callers should not use this — the recv-driven path is
 * the right one for real driver traffic. Convention matches the
 * other `net_test_*` exports in this file (see
 * `net_test_force_boot_deferred_dhcp` etc.).
 */
int net_test_inject_rx_frame(const uint8_t *frame, size_t len)
{
    return net_input_frame_into_stack(frame, len);
}

/*
 * Test-only: drive the same pbuf_alloc + pbuf_take pair the
 * production RX path uses, then read the assembled chain back into
 * `dest` so the caller can byte-compare against the source. Frees
 * the pbuf before returning (does NOT hand to slm_netif.input —
 * the goal is to validate chain assembly, not L3 routing).
 *
 * Why this exists separately from `net_test_inject_rx_frame`:
 * `inject` runs the full production code path including
 * `slm_netif.input`, but lwIP's `ethernet_input` only reads the L2
 * header (first 14 B), so a regression that fills only the first
 * pool slot via `memcpy(p->payload, src, len)` instead of
 * `pbuf_take(p, src, len)` would still satisfy `inject`'s
 * "rx_packets advanced, rx_dropped flat" assertions — the test
 * couldn't see the corrupted tail. This helper exposes the chain
 * for byte-level inspection so the test can detect the regression
 * mode #585 explicitly calls out.
 *
 * Returns the number of bytes copied into `dest` (== len on
 * success), or -1 if alloc or take failed, -2 if `dest_len < len`.
 *
 * This deliberately duplicates the alloc + take call in
 * `net_input_frame_into_stack`. The duplication is the point: a
 * regression that touches the production helper's take call won't
 * be caught by the duplicate, BUT the duplicate catches regressions
 * to any of (PBUF_POOL slot size, pbuf_alloc chain semantics,
 * pbuf_take chain handling) that would silently affect both. A
 * full end-to-end test would require splitting the production
 * helper into "alloc + take" and "input" phases just for testing,
 * which would expose the pbuf for inspection at the cost of an
 * artificial seam in production code. Two test paths (inject for
 * the production code path; this one for byte-level chain
 * verification) is the lower-cost trade.
 */
int net_test_alloc_take_readback(const uint8_t *frame, size_t len,
                                 uint8_t *dest, size_t dest_len)
{
    if (dest_len < len) {
        return -2;
    }
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
    if (!p) {
        return -1;
    }
    if (pbuf_take(p, frame, (u16_t)len) != ERR_OK) {
        pbuf_free(p);
        return -1;
    }
    u16_t copied = pbuf_copy_partial(p, dest, (u16_t)len, 0);
    pbuf_free(p);
    return (int)copied;
}

void net_poll(void) {
    /*
     * Drive the USB core's hot-plug retry path even before net_init
     * has run — usb_core_hotplug_poll() is a no-op when no HCD is
     * registered, and returns immediately once a device has been
     * enumerated. On Jetson this is what notices a post-kexec
     * re-plug and kicks off the Phase 3A enumeration sequence (#309).
     *
     * Once the USB device has enumerated, retry the CDC-ECM probe so
     * the class driver can bind. Idempotent — subsequent ticks return
     * 0 immediately once bound. This is the Phase 4 hookup the
     * cdc_ecm.h header note describes.
     *
     * Both calls run unconditionally on every platform (not gated by
     * #ifdef). On QEMU / Pi 5 / x86-64 there is never a USB device to
     * enumerate, so each call is an atomic-load early-return — one
     * function call and one cache-hot load per ~100 Hz tick, well
     * below anything that would show up on a profile. Keeping the
     * call site platform-agnostic avoids duplicating the CMake
     * platform gate in C and mirrors the "USB core compiles on every
     * platform" design in docs/networking.md.
     */
    /* net_poll has more than one caller: net_pump, plus the shell's
     * ping loop and net_http_get_file, which poll inline while
     * net_pump is preempted mid-call (#1065). The USB hot-plug path
     * below runs outside the lwIP core lock (enumeration is slow and
     * must not run IRQs-off), so a reentrancy flag keeps a second
     * caller from entering it while the first is mid-enumeration.
     * Test-and-set under irq_save is atomic: every caller is pinned
     * to CPU 0 (see kernel/net/sys_arch.c). */
    {
        static bool usb_poll_active;
        sys_prot_t lev = lwip_core_lock();
        bool enter = !usb_poll_active;
        usb_poll_active = true;
        lwip_core_unlock(lev);
        if (enter) {
            (void)usb_core_hotplug_poll();
            (void)cdc_ecm_probe_and_register();
            usb_poll_active = false;
        }
    }

    if (!net_initialized) {
        return;
    }

    /* Everything from here to the watchdog runs under the lwIP core
     * lock (#1065): the driver ops (recv fills the shared static
     * rx_packet_buf; send runs inside lwIP's linkoutput under the
     * same lock), lwIP input and timers, DHCP/ping state, and the
     * per-session TX drains. Holding it for the whole body also makes
     * two concurrent net_poll callers take turns instead of
     * interleaving. Nothing in here sleeps or yields. */
    sys_prot_t core = lwip_core_lock();

    /* Defensive: net_init guarantees active_driver was non-NULL at
     * the time it ran, but nothing prevents later code from clearing
     * the slot (tests, future hot-unplug paths). Bail rather than
     * NULL-deref the driver ops below. */
    if (active_driver == NULL) {
        lwip_core_unlock(core);
        return;
    }

    /* Drain TX completions first (#204). The driver's send() submits
     * asynchronously and returns; the actual completion arrives via
     * the device writing to the TX used ring. tx_reap walks that ring
     * and frees the pool buffers so subsequent sends can reuse them.
     * Optional op — drivers that complete TX synchronously inside
     * send() may leave it NULL. */
    if (active_driver->tx_reap) {
        active_driver->tx_reap();
    }

    net_sync_link_state();

    /* Drain ALL frames the driver has buffered, not just one.
     *
     * This loop replaces a single recv() call (#581 throughput
     * follow-up). The cdc_ecm driver holds CDC_ECM_RX_SLOTS = 4
     * completed RX URBs; each `recv()` returns at most one frame
     * and clears one slot. With single-recv-per-tick and a ~100 Hz
     * net_pump cadence, an 8 KB framed `xput chunk` command (≈6
     * TCP segments) takes 60 ms just to surface in the lwip stack
     * regardless of network speed — capping per-chunk turnaround
     * and 1 GB upload throughput at ~2 MB/min independent of every
     * other fix in this thread (PBUF_POOL leak #588, persistent-fd
     * #591, larger chunks #592, no-echo #593).
     *
     * Bounds on the loop:
     *   - cdc_ecm slot count is small (4) and the driver re-submits
     *     on every successful recv, so the loop runs at most 4×
     *     before further frames need a new USB completion.
     *   - lwip's heap and pool budgets are unchanged; pbuf alloc
     *     can fail even mid-loop and we just bump rx_dropped and
     *     bail (next tick will retry).
     *   - We do NOT yield mid-loop. The whole body runs under the
     *     lwIP core lock, so nothing preempts net_pump here, and
     *     yielding would re-introduce the per-frame tick overhead
     *     this fix removes.
     *
     * Allocation rationale (PBUF_POOL not PBUF_RAM) and the
     * pbuf_take chained-pbuf reasoning are unchanged from
     * PR #584 — kept inline so the per-loop iteration self-
     * documents. */
    for (;;) {
        int len = active_driver->recv(rx_packet_buf, sizeof(rx_packet_buf));
        if (len <= 0) {
            break;   /* nothing more buffered; wait for next tick */
        }
        net_input_frame_into_stack(rx_packet_buf, (size_t)len);
    }

    /* Process lwIP timers */
    sys_check_timeouts();

    /* DHCP auto-start timeout fallback (issue #197) */
    net_dhcp_check_timeout();

    /* Announce DHCP binds (issue #201). Polled here rather than via
     * netif_set_status_callback because lwIP suppresses the callback
     * when the bound IP equals the prior static IP — common under
     * QEMU SLIRP. */
    net_check_dhcp_bind_transition();

    /* Check ping timeout (1 second) */
    if (ping_state.pending) {
        uint32_t now = sys_now();
        if (now - ping_state.send_time > 1000) {
            if (ping_state.callback) {
                ping_state.callback(ping_state.seq, ping_state.addr, 0, false,
                                   ping_state.user);
            }
            ping_state.pending = false;
        }
    }

    /* Drain TX + complete teardown for any TCP shell sessions. */
    shell_io_tcp_poll();

    /* Bridge `tel.*` msg_router topics to the telemetry-feed TCP server.
     * No-op when the server is not running. */
    tcp_telemetry_server_poll();

    /* Drive the 1-Hz periodic publishers (tel.cpu / tel.stl / tel.mem).
     * Cheap when the publish window hasn't elapsed. Runs before the
     * server poll above on the next tick so a freshly-published sample
     * gets fanned out without an extra pump round-trip. Must stay
     * inside the core lock: its between-publish drains re-enter
     * tcp_telemetry_server_poll(), which runs tcp_write/tcp_output/
     * tcp_close on live session pcbs. */
    admin_telemetry_periodic_pump(sys_now());

    /* RX-stall watchdog. Cheap when not alarmed (a load + compare).
     * Inside the core lock: it computes sys_now() - last_rx, and a
     * caller preempted between those reads while net_pump records a
     * newer last_rx would see the subtraction wrap and raise a false
     * "RX stalled (0 ms idle)" alarm (seen on pi-5-1, #1065). */
    net_watchdog_check();

    lwip_core_unlock(core);
}

/*
 * Background task body that drives net_poll() so RX and lwIP timers
 * keep running. Spawned at TASK_PRIORITY_IDLE (see
 * kernel/src/main.c) so shell, tests, and workloads preempt it
 * trivially.
 *
 * Cadence: yield() between polls when work was done; sleep_ms(10)
 * only when the last poll was a no-op. This is the load-bearing
 * change for #597 throughput — pre-fix, net_pump always slept
 * 10 ms after each poll, capping the RX processing rate at ~100 Hz.
 * For `xput-bin` uploads on a fresh kernel boot, that throttled the
 * pbuf drain into our shell ring to ~600 KB/s ceiling regardless
 * of any LFS- or ring-side optimization. With yield() while the
 * peer is actively pushing data, the loop runs as fast as the
 * shell task can drain the ring; on the throughput target
 * SmolLM2-135M (~100 MB) this lifted the observed rate from
 * ~220 KB/s past 1 MB/s.
 *
 * The sleep-when-idle path keeps power consumption sane when no
 * traffic is arriving. The packet counter delta tells us whether
 * "real work" happened, vs. just a hot-plug retry or sys_check_timeouts
 * (those count as no-ops for cadence purposes).
 *
 * Entry function lives here (next to net_poll) rather than in
 * main.c so platform init only needs to task_create it, not know
 * the body. Safe to call before net_init runs — net_poll returns
 * early when net_initialized is false, so this task spins at
 * near-zero cost until the shell brings up networking.
 */
void net_pump_task_entry(void *arg)
{
    (void)arg;
    uint64_t prev_rx = 0;
    /* From here on a task can be preempted mid-lwIP-call by net_pump,
     * so start checking that every raw-API call holds the core lock
     * (#1065). */
    lwip_core_check_arm(true);
    for (;;) {
        net_poll();
        /* Non-atomic 64-bit read: net_pump runs only on CPU 0 today
         * and is the sole writer of net_statistics.rx_packets via
         * net_poll → on_recv. If a future change moves the lwIP
         * timer or the cdc_ecm RX path to another CPU, this read
         * needs an atomic_load or a memory barrier. */
        uint64_t rx = net_statistics.rx_packets;
        if (rx != prev_rx) {
            /* Active traffic — yield-only between polls so the
             * shell task draining the ring can keep up. */
            prev_rx = rx;
            yield();
        } else {
            /* Idle — sleep 10 ms to leave CPU for other work and
             * let the timer wheel advance. */
            sleep_ms(10);
        }
    }
}

int net_get_info(struct net_info *info) {
    if (!info) {
        return NET_E_INVAL;
    }
    if (!net_initialized) {
        return NET_E_NOT_INIT;
    }

    active_driver->get_mac(info->mac);
    info->ip_addr = slm_netif.ip_addr.addr;
    info->netmask = slm_netif.netmask.addr;
    info->gateway = slm_netif.gw.addr;
    info->link_up = (slm_netif.flags & NETIF_FLAG_LINK_UP) != 0;
    info->dhcp_enabled = dhcp_requested;

    /* Derive detailed DHCP status from lwIP's view of the netif */
    if (dhcp_fallback_done) {
        info->dhcp_status = NET_DHCP_FAILED;
    } else if (dhcp_requested) {
        info->dhcp_status = dhcp_supplied_address(&slm_netif)
            ? NET_DHCP_BOUND
            : NET_DHCP_PENDING;
    } else {
        info->dhcp_status = NET_DHCP_DISABLED;
    }

    return 0;
}

int net_set_static_ip(uint32_t ip_addr, uint32_t netmask, uint32_t gateway) {
    if (!net_initialized) {
        return NET_E_NOT_INIT;
    }

    /* dhcp_stop + netif_set_addr from task context — core lock. */
    sys_prot_t lev = lwip_core_lock();

    /* Stop DHCP if running */
    if (dhcp_started) {
        dhcp_stop(&slm_netif);
        dhcp_started = false;
    }
    dhcp_requested = false;
    dhcp_timeout_armed = false;
    dhcp_fallback_done = false;
    dhcp_retry_on_carrier = false;

    /* Set static IP */
    ip4_addr_t ip, nm, gw;
    ip.addr = ip_addr;
    nm.addr = netmask;
    gw.addr = gateway;

    netif_set_addr(&slm_netif, &ip, &nm, &gw);

    lwip_core_unlock(lev);

    char ip_str[16];
    net_ip_to_str(ip_addr, ip_str);
    INFO("Static IP set: %s", ip_str);

    return 0;
}

int net_enable_dhcp(void) {
    if (!net_initialized) {
        return NET_E_NOT_INIT;
    }

    /* dhcp_* flags and dhcp_start race net_pump's link-state sync;
     * hold the core lock across the whole decision. */
    sys_prot_t lev = lwip_core_lock();

    dhcp_requested = true;
    dhcp_fallback_done = false;
    dhcp_retry_on_carrier = false;

    if (dhcp_started) {
        lwip_core_unlock(lev);
        return NET_OK;
    }

    dhcp_timeout_armed = false;
    if (net_link_is_up()) {
        int rc = net_start_dhcp_client("manual request");
        lwip_core_unlock(lev);
        return rc;
    }

    lwip_core_unlock(lev);
    INFO("DHCP request deferred until link-ready");
    return NET_OK;
}

int net_ping(uint32_t addr, uint16_t seq, ping_callback_t callback, void *user) {
    if (!net_initialized) {
        return NET_E_NOT_INIT;
    }

    /* pbuf_alloc / raw_sendto and the ping_state handoff to the
     * net_pump-side ping_recv callback — core lock. The pending check
     * is inside it too, so the check and the set below are atomic. */
    sys_prot_t lev = lwip_core_lock();

    if (ping_state.pending) {
        lwip_core_unlock(lev);
        return NET_E_BUSY;  /* Previous ping still pending */
    }

    /* Create ICMP echo request */
    struct pbuf *p = pbuf_alloc(PBUF_IP, 8 + 32, PBUF_RAM);
    if (!p) {
        lwip_core_unlock(lev);
        return NET_E_NO_MEM;
    }

    /* Fill in ICMP header */
    uint8_t *icmp = (uint8_t *)p->payload;
    icmp[0] = 8;        /* Type: Echo Request */
    icmp[1] = 0;        /* Code: 0 */
    icmp[2] = 0;        /* Checksum (calculated below) */
    icmp[3] = 0;
    icmp[4] = 0;        /* Identifier high */
    icmp[5] = 1;        /* Identifier low */
    icmp[6] = seq >> 8; /* Sequence high */
    icmp[7] = seq & 0xFF; /* Sequence low */

    /* Payload (timestamp or pattern) */
    for (int i = 0; i < 32; i++) {
        icmp[8 + i] = i;
    }

    /* Calculate checksum */
    uint32_t sum = 0;
    for (int i = 0; i < 40; i += 2) {
        sum += (icmp[i] << 8) | icmp[i + 1];
    }
    sum = (sum >> 16) + (sum & 0xFFFF);
    sum += (sum >> 16);
    uint16_t checksum = ~sum;
    icmp[2] = checksum >> 8;
    icmp[3] = checksum & 0xFF;

    /* Save state for reply */
    ping_state.callback = callback;
    ping_state.user = user;
    ping_state.seq = seq;
    ping_state.addr = addr;
    ping_state.send_time = sys_now();
    ping_state.pending = true;

    /* Send via raw IP */
    ip4_addr_t dest;
    dest.addr = addr;

    err_t err = raw_sendto(ping_pcb, p, &dest);
    pbuf_free(p);

    if (err != ERR_OK) {
        ping_state.pending = false;
        lwip_core_unlock(lev);
        return NET_E_GENERIC;
    }

    lwip_core_unlock(lev);
    return 0;
}

void net_get_stats(struct net_stats *stats) {
    if (stats) {
        *stats = net_statistics;
    }
}

void net_stats_rx_no_buffers_inc(void) {
    net_statistics.rx_no_buffers++;
}

char *net_ip_to_str(uint32_t addr, char *buf) {
    uint8_t *b = (uint8_t *)&addr;
    /* Simple integer to string conversion */
    char *p = buf;
    for (int i = 0; i < 4; i++) {
        uint8_t n = b[i];
        if (n >= 100) {
            *p++ = '0' + (n / 100);
            n %= 100;
            *p++ = '0' + (n / 10);
            n %= 10;
        } else if (n >= 10) {
            *p++ = '0' + (n / 10);
            n %= 10;
        }
        *p++ = '0' + n;
        if (i < 3) *p++ = '.';
    }
    *p = '\0';
    return buf;
}

const char *net_strerror(int err) {
    switch (err) {
        case NET_OK:            return "ok";
        case NET_E_GENERIC:     return "unspecified error";
        case NET_E_NOT_INIT:    return "network not initialized";
        case NET_E_NO_DRIVER:   return "no driver registered";
        case NET_E_NO_DEVICE:   return "device not found";
        case NET_E_NO_MEM:      return "out of memory";
        case NET_E_BUSY:        return "busy";
        case NET_E_TIMEOUT:     return "timeout";
        case NET_E_INVAL:       return "invalid argument";
        case NET_E_TOO_LARGE:   return "packet too large";
        case NET_E_LINK_DOWN:   return "link down";
        case NET_E_PROTO:       return "protocol error";
        default:                return "unknown";
    }
}

int net_str_to_ip(const char *str, uint32_t *addr) {
    if (!str || !addr) {
        return NET_E_INVAL;
    }

    uint8_t octets[4];
    int octet = 0;
    int value = 0;
    int digits = 0;

    for (const char *p = str; ; p++) {
        if (*p >= '0' && *p <= '9') {
            value = value * 10 + (*p - '0');
            digits++;
            if (value > 255 || digits > 3) {
                return NET_E_INVAL;
            }
        } else if (*p == '.' || *p == '\0') {
            if (digits == 0 || octet >= 4) {
                return NET_E_INVAL;
            }
            octets[octet++] = value;
            value = 0;
            digits = 0;
            if (*p == '\0') break;
        } else {
            return NET_E_INVAL;
        }
    }

    if (octet != 4) {
        return NET_E_INVAL;
    }

    *addr = octets[0] | (octets[1] << 8) | (octets[2] << 16) | (octets[3] << 24);
    return 0;
}

bool net_is_up(void) {
    return net_initialized && (slm_netif.flags & NETIF_FLAG_LINK_UP);
}
