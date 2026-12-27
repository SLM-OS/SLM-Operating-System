/**
 * lwIP Integration for SLM-OS
 *
 * Bridges the lwIP TCP/IP stack to the registered network drivers and
 * provides the net_* API. Since #25 there is one lwIP netif per
 * registered driver class (net_driver.h): "eth0" for the board's wired
 * NIC and "usb0" for a USB CDC-ECM adapter, both up when present, each
 * with its own DHCP client and carrier state, and a default-route
 * policy that prefers eth0 (docs/networking.md "Interfaces and
 * routing").
 */

#include "net.h"
#include "net_driver.h"
#include "usb.h"
#include "cdc_ecm.h"
#include "debug.h"
#include "timer.h"
#include "sched.h"          /* yield() for net_pump fast cadence (#597) */
#include "task.h"           /* task_current / task_sleep_wake (net_driver_rx_wake) */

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
#include "iperf3d.h"
#include "bulk_xfer.h"
#include "lua_slm.h"
#include "session_reap.h"
#if defined(NET_SSHD)
#include "ssh/sshd.h"
#endif
#include "netif/ethernet.h"
#include "arch/sys_arch.h"

#include <string.h>

_Static_assert(NET_MAX_IFACES == NET_IF_COUNT,
               "net.h NET_MAX_IFACES must match net_driver.h NET_IF_COUNT");

/* -------------------------------------------------------------------------- */
/* Interface slots                                                             */
/* -------------------------------------------------------------------------- */

#ifndef NET_DHCP_TIMEOUT_DEFAULT_MS
#define NET_DHCP_TIMEOUT_DEFAULT_MS  10000
#endif

/*
 * One slot per interface class. The slot owns the lwIP netif, the DHCP
 * client bookkeeping (issue #197 auto-DHCP + fallback) and the carrier
 * state (#25 contract in net_driver.h) for that interface.
 *
 * Everything except `driver`, `link_down_latched` and
 * `link_driver_events` is touched only under the lwIP core lock or
 * from single-threaded init. `driver` is a plain pointer written by
 * net_register_driver() (boot or net_poll's probe path) and read
 * under the core lock.
 *
 * DHCP fields (per netif, as before #25 for the single netif):
 *   dhcp_requested   DHCP wanted (auto at attach, or net_enable_dhcp).
 *   dhcp_started     lwIP's dhcp_start() ran and has not been stopped.
 *   dhcp_start_time  meaningful only while dhcp_timeout_armed: start of
 *                    the fallback budget. Deferred starts (no carrier)
 *                    leave it disarmed so slow link bring-up does not
 *                    eat the budget before the first DISCOVER.
 *   dhcp_fallback_done  timed out to the static fallback address.
 *   dhcp_retry_on_carrier  restart DHCP on the next carrier up (#25).
 *   static_configured   net_set_static_ip_if() set a real address; it
 *                    counts as "leased" for the default-route policy.
 */
struct net_if_slot {
    const struct net_driver *driver;
    struct netif netif;
    const char *name;
    char lwip_name[2];
    bool attached;
    bool init_failed;           /* driver init() failed; retried on re-register */
    int  init_rc;               /* that init()'s return code (#1347) */
    bool attaching;             /* claimed by one net_attach_pending() caller (core lock) */
    bool admin_down;            /* `ifconfig <if> down`: no traffic, no route */
    uint64_t rx_copy_frames;    /* frames net_poll took through the copy path */
    uint64_t bound_us;          /* net_now_us() of the last DHCP bind */
    /* DHCP phase trace, armed by net_dhcp_measure() only. */
    bool     dtr_armed;
    struct net_dhcp_timing dtr;
    const struct net_driver *init_failed_drv;

    bool     dhcp_requested;
    bool     dhcp_started;
    bool     last_was_bound;
    bool     dhcp_timeout_armed;
    bool     dhcp_fallback_done;
    bool     dhcp_retry_on_carrier;
    bool     dhcp_test_force_start_fail;
    bool     static_configured;
    uint32_t dhcp_start_time;
    uint32_t dhcp_bind_count;
    uint32_t static_ip_fallback;
    uint32_t static_nm_fallback;
    uint32_t static_gw_fallback;

    bool     link_down_latched;     /* atomic */
    uint32_t link_driver_events;    /* atomic */
    struct net_link_stats link_stats;

    struct net_stats stats;
};

static struct net_if_slot if_slots[NET_IF_COUNT] = {
    [NET_IF_ETH] = { .name = "eth0", .lwip_name = { 'e', 't' } },
    [NET_IF_USB] = { .name = "usb0", .lwip_name = { 'u', 's' } },
};

static bool net_initialized = false;
/* lwip_init() is documented as one-shot for the lifetime of the
 * process — calling it twice re-initializes pool linked lists that
 * may still hold live entries. `net stop` / `net restart` (#609)
 * needs to bring the netifs up and down without re-running it, so
 * track the lwIP-subsystem state separately from the netif state.
 * Initial value false; flipped to true after the very first
 * `net_init()` and never reset. */
static bool lwip_subsystem_initialized = false;

/* Runtime-adjustable so tests can force the fallback path in seconds
 * rather than waiting the full default. Production callers don't need
 * to touch this. Shared by every interface. */
static uint32_t dhcp_timeout_ms = NET_DHCP_TIMEOUT_DEFAULT_MS;

/* Aggregate statistics over every interface (net_get_stats). */
static struct net_stats net_statistics;

/* Default-route bookkeeping: the slot index netif_default points at,
 * or -1. Written under the core lock. */
static int default_slot = -1;

static struct net_if_slot *slot_of_netif(struct netif *netif)
{
    return (struct net_if_slot *)netif->state;
}

static struct net_if_slot *slot_at(int idx)
{
    if (idx < 0 || idx >= NET_IF_COUNT) {
        return NULL;
    }
    return &if_slots[idx];
}

/* Microseconds since boot (the platform counter). */
static uint64_t net_now_us(void)
{
    uint64_t c = timer_get_count();
    uint64_t f = timer_get_frequency();
    return (c / f) * 1000000u + ((c % f) * 1000000u) / f;
}


int net_dhcp_frame_type(const uint8_t *f, size_t len)
{
    if (f == NULL || len < 14 + 20 + 8 + 240 + 3) {
        return 0;
    }
    if (f[12] != 0x08 || f[13] != 0x00) {
        return 0;                                   /* not IPv4 */
    }
    const uint8_t *ip = f + 14;
    size_t ihl = (size_t)(ip[0] & 0x0F) * 4u;
    if ((ip[0] >> 4) != 4 || ihl < 20 || ip[9] != 17) {
        return 0;                                   /* not UDP */
    }
    if (((ip[6] & 0x1F) | ip[7]) != 0) {
        return 0;                                   /* fragment */
    }
    if (len < 14 + ihl + 8 + 240 + 3) {
        return 0;
    }
    const uint8_t *udp = ip + ihl;
    unsigned sport = ((unsigned)udp[0] << 8) | udp[1];
    unsigned dport = ((unsigned)udp[2] << 8) | udp[3];
    if (!((sport == 68 && dport == 67) || (sport == 67 && dport == 68))) {
        return 0;
    }
    const uint8_t *bootp = udp + 8;
    if (bootp[236] != 99 || bootp[237] != 130 || bootp[238] != 83 || bootp[239] != 99) {
        return 0;                                   /* no DHCP magic cookie */
    }
    size_t i = (size_t)(bootp + 240 - f);
    while (i + 1 < len) {
        uint8_t code = f[i];
        if (code == 0) {                            /* pad */
            i++;
            continue;
        }
        if (code == 255) {                          /* end */
            break;
        }
        uint8_t olen = f[i + 1];
        if (i + 2 + olen > len) {
            break;
        }
        if (code == 53 && olen == 1) {
            return f[i + 2];
        }
        i += 2u + olen;
    }
    return 0;
}

/* Record the first DISCOVER/OFFER/REQUEST/ACK of an armed measurement.
 * Core lock held. */
static void slot_dhcp_trace(struct net_if_slot *s, const uint8_t *f, size_t len, bool tx)
{
    int t = net_dhcp_frame_type(f, len);
    if (t == 0) {
        return;
    }
    uint64_t now = net_now_us();
    struct net_dhcp_timing *d = &s->dtr;
    if (tx && t == 1 && d->discover_us == 0) {
        d->discover_us = now;
    } else if (!tx && t == 2 && d->offer_us == 0) {
        d->offer_us = now;
    } else if (tx && t == 3 && d->request_us == 0) {
        d->request_us = now;
    } else if (!tx && t == 5 && d->ack_us == 0) {
        d->ack_us = now;
    }
}

static bool slot_link_is_up(const struct net_if_slot *s)
{
    return s->attached && (s->netif.flags & NETIF_FLAG_LINK_UP) != 0;
}

/* -------------------------------------------------------------------------- */
/* Driver Registration                                                         */
/* -------------------------------------------------------------------------- */

void net_register_driver(const struct net_driver *drv) {
    if (drv == NULL) {
        for (int i = 0; i < NET_IF_COUNT; i++) {
            if_slots[i].driver = NULL;
        }
        return;
    }
    unsigned cls = drv->iface;
    if (cls >= NET_IF_COUNT) {
        WARN("net: driver %s has bad interface class %u; ignored",
             drv->name ? drv->name : "?", cls);
        return;
    }
    if_slots[cls].driver = drv;
    if (if_slots[cls].init_failed_drv != drv) {
        if_slots[cls].init_failed = false;
    }
}

const struct net_driver *net_get_driver_class(enum net_if_class cls) {
    struct net_if_slot *s = slot_at((int)cls);
    return s ? s->driver : NULL;
}

int net_primary_iface(void) {
    int d = default_slot;
    if (d >= 0 && if_slots[d].attached && if_slots[d].driver != NULL) {
        return d;
    }
    for (int i = 0; i < NET_IF_COUNT; i++) {
        if (if_slots[i].driver != NULL) {
            return i;
        }
    }
    return -1;
}

const struct net_driver *net_get_driver(void) {
    int p = net_primary_iface();
    return p >= 0 ? if_slots[p].driver : NULL;
}

const char *net_iface_name(int idx) {
    struct net_if_slot *s = slot_at(idx);
    return s ? s->name : NULL;
}

int net_iface_lookup(const char *name) {
    if (name == NULL) {
        return -1;
    }
    for (int i = 0; i < NET_IF_COUNT; i++) {
        if (strcmp(name, if_slots[i].name) == 0) {
            return i;
        }
    }
    return -1;
}

bool net_iface_attached(int idx) {
    struct net_if_slot *s = slot_at(idx);
    return s != NULL && s->attached;
}

int net_default_iface(void) {
    return default_slot;
}

/* -------------------------------------------------------------------------- */
/* DHCP per interface                                                          */
/* -------------------------------------------------------------------------- */

/* Core lock held. */
static int net_start_dhcp_client(struct net_if_slot *s, const char *reason) {
    if (s->dhcp_started) {
        return NET_OK;
    }

    if (s->dhcp_test_force_start_fail || dhcp_start(&s->netif) != ERR_OK) {
        s->dhcp_test_force_start_fail = false;
        s->dhcp_requested = false;
        s->dhcp_started = false;
        s->dhcp_timeout_armed = false;
        s->dhcp_fallback_done = false;
        ERROR("Failed to start DHCP client on %s", s->name);
        return NET_E_NO_MEM;
    }

    s->dhcp_requested = true;
    s->dhcp_started = true;
    s->dhcp_start_time = sys_now();
    s->dhcp_timeout_armed = true;
    s->dhcp_fallback_done = false;
    s->last_was_bound = false;  /* #201: announce on next BOUND */
    if (reason != NULL) {
        INFO("DHCP client started on %s (%s)", s->name, reason);
    } else {
        INFO("DHCP client started on %s", s->name);
    }
    return NET_OK;
}

void net_set_dhcp_timeout_ms(uint32_t ms) {
    /* Accept any value including 0 — tests use 0 to trigger fallback
     * immediately on the next check. */
    dhcp_timeout_ms = ms;
}

uint32_t net_get_dhcp_timeout_ms(void) {
    return dhcp_timeout_ms;
}

void net_test_force_boot_deferred_dhcp_if(int idx);

void net_test_force_boot_deferred_dhcp(void) {
    net_test_force_boot_deferred_dhcp_if(net_primary_iface());
}

/* Tests that drop the wrapped link pin the interface first: with the
 * link down the primary can move to another NIC (#1386). */
void net_test_force_boot_deferred_dhcp_if(int idx) {
    struct net_if_slot *s = slot_at(idx);
    if (s == NULL) {
        return;
    }
    s->dhcp_requested = true;
    s->dhcp_started = false;
    s->dhcp_timeout_armed = false;
    s->dhcp_fallback_done = false;
    s->dhcp_retry_on_carrier = false;
    s->dhcp_start_time = 0;
}

void net_test_force_dhcp_start_fail(void) {
    struct net_if_slot *s = slot_at(net_primary_iface());
    if (s != NULL) {
        s->dhcp_test_force_start_fail = true;
    }
}

/* Core lock held (or single caller). Returns 1 if the fallback fired. */
static int slot_dhcp_check_timeout(struct net_if_slot *s) {
    if (!s->attached || !s->dhcp_requested || s->dhcp_fallback_done ||
        !s->dhcp_timeout_armed) {
        return 0;
    }
    if (dhcp_supplied_address(&s->netif)) {
        return 0;
    }

    uint32_t elapsed = sys_now() - s->dhcp_start_time;
    if (elapsed < dhcp_timeout_ms) {
        return 0;
    }

    WARN("DHCP timeout on %s after %u ms; falling back to static IP",
         s->name, elapsed);
    if (s->dhcp_started) {
        dhcp_stop(&s->netif);
    }
    s->dhcp_requested = false;
    s->dhcp_started = false;
    s->dhcp_timeout_armed = false;
    s->dhcp_fallback_done = true;
    s->dhcp_retry_on_carrier = true;  /* #25: retry DHCP on the next carrier up */
    ip4_addr_t ip, nm, gw;
    ip.addr = s->static_ip_fallback;
    nm.addr = s->static_nm_fallback;
    gw.addr = s->static_gw_fallback;
    netif_set_addr(&s->netif, &ip, &nm, &gw);
    return 1;
}

/*
 * Check whether DHCP has exceeded its bind timeout on any interface and
 * fall back to that interface's static IP if so. Called from net_poll()
 * once per poll; tests call it directly to trigger the fallback
 * deterministically. Returns 1 if a fallback fired, 0 otherwise.
 */
int net_dhcp_check_timeout(void) {
    int fired = 0;
    for (int i = 0; i < NET_IF_COUNT; i++) {
        if (slot_dhcp_check_timeout(&if_slots[i])) {
            fired = 1;
        }
    }
    return fired;
}

/* -------------------------------------------------------------------------- */
/* Carrier events (#25, contract in net_driver.h)                              */
/* -------------------------------------------------------------------------- */

/*
 * net_driver_link_event*() may run in an IRQ handler on any CPU, so they
 * touch only the slot's atomics. `link_down_latched` records "carrier
 * was seen down" until net_sync_link_state() consumes it; the driver
 * updates its link_status() value before calling, and the sync reads
 * (exchanges) the latch before it reads link_status(), so a down event
 * is either consumed together with a level that reflects it or left
 * latched for the next poll.
 */
static void slot_link_event(struct net_if_slot *s, bool up) {
    __atomic_fetch_add(&s->link_driver_events, 1u, __ATOMIC_RELAXED);
    if (!up) {
        __atomic_store_n(&s->link_down_latched, true, __ATOMIC_RELEASE);
    }
}

void net_driver_link_event(bool up) {
    slot_link_event(&if_slots[NET_IF_ETH], up);
}

void net_driver_link_event_from(const struct net_driver *drv, bool up) {
    if (drv != NULL && drv->iface < NET_IF_COUNT) {
        slot_link_event(&if_slots[drv->iface], up);
    }
}

int net_get_link_stats_if(int idx, struct net_link_stats *out) {
    struct net_if_slot *s = slot_at(idx);
    if (out == NULL || s == NULL) {
        return NET_E_INVAL;
    }
    sys_prot_t lev = lwip_core_lock();
    *out = s->link_stats;
    lwip_core_unlock(lev);
    out->driver_events = __atomic_load_n(&s->link_driver_events, __ATOMIC_RELAXED);
    return 0;
}

int net_get_link_stats(struct net_link_stats *out) {
    if (out == NULL) {
        return NET_E_INVAL;
    }
    int p = net_primary_iface();
    return net_get_link_stats_if(p >= 0 ? p : NET_IF_ETH, out);
}

/*
 * Carrier-change log (#25, net.h). Written under the core lock by the
 * transitions below; printed by net_linklog_flush() from net_poll()
 * after the core lock is released, so no UART output happens with IRQs
 * masked and each change prints exactly once.
 */
static struct net_link_event linklog[NET_LINKLOG_LEN];
static uint32_t linklog_total;      /* entries logged (core lock) */
static uint32_t linklog_printed;    /* entries printed (core lock) */

/* Core lock held. */
static void linklog_add(const struct net_if_slot *s, bool up, bool replayed) {
    struct net_link_event *e = &linklog[linklog_total % NET_LINKLOG_LEN];
    e->us = net_now_us();
    e->seq = linklog_total + 1u;
    e->iface = (uint8_t)(s - if_slots);
    e->up = up;
    e->replayed = replayed;
    linklog_total++;
}

int net_linklog_read(struct net_link_event *out, int max) {
    if (out == NULL || max <= 0) {
        return 0;
    }
    sys_prot_t lev = lwip_core_lock();
    uint32_t total = linklog_total;
    uint32_t n = total < NET_LINKLOG_LEN ? total : NET_LINKLOG_LEN;
    if (n > (uint32_t)max) {
        n = (uint32_t)max;
    }
    for (uint32_t i = 0; i < n; i++) {
        out[i] = linklog[(total - n + i) % NET_LINKLOG_LEN];
    }
    lwip_core_unlock(lev);
    return (int)n;
}

uint32_t net_linklog_count(void) {
    sys_prot_t lev = lwip_core_lock();
    uint32_t n = linklog_total;
    lwip_core_unlock(lev);
    return n;
}

/* Called from net_poll() after its core-lock section. Entries that the
 * ring overwrote before they were printed are skipped (the ring holds
 * 64; net_poll runs every ~10 ms, so only a test can get that far). */
static void net_linklog_flush(void) {
    struct net_link_event batch[8];
    for (;;) {
        int n = 0;
        sys_prot_t lev = lwip_core_lock();
        if (linklog_total - linklog_printed > NET_LINKLOG_LEN) {
            linklog_printed = linklog_total - NET_LINKLOG_LEN;
        }
        while (linklog_printed != linklog_total && n < 8) {
            batch[n++] = linklog[linklog_printed % NET_LINKLOG_LEN];
            linklog_printed++;
        }
        lwip_core_unlock(lev);
        if (n == 0) {
            return;
        }
        for (int i = 0; i < n; i++) {
            uart_printf(NET_LINKLOG_FMT "\n", NET_LINKLOG_ARGS(&batch[i]));
        }
    }
}

/* Core lock held. */
static void net_link_went_down(struct net_if_slot *s, bool replayed) {
    if (s->dhcp_requested && s->dhcp_started &&
        !dhcp_supplied_address(&s->netif)) {
        /*
         * Mid-discovery link drop: stop lwIP's DHCP state machine
         * and pause the fallback timer entirely while carrier is
         * down. When the link comes back, net_start_dhcp_client()
         * restarts DHCP with a fresh deadline instead of letting
         * the old timeout expire during the outage.
         */
        dhcp_stop(&s->netif);
        s->dhcp_started = false;
        s->dhcp_start_time = 0;
        s->dhcp_timeout_armed = false;
        INFO("DHCP on %s paused waiting for link restore", s->name);
    }
    netif_set_link_down(&s->netif);
    s->link_stats.down_transitions++;
    s->link_stats.last_change_ms = sys_now();
    linklog_add(s, false, replayed);
}

/* Core lock held. netif_set_link_up() makes lwIP re-confirm a bound
 * lease (DHCP REBOOT) and restart a discovery already running. */
static void net_link_went_up(struct net_if_slot *s, bool replayed) {
    netif_set_link_up(&s->netif);
    s->link_stats.up_transitions++;
    s->link_stats.last_change_ms = sys_now();
    linklog_add(s, true, replayed);
    if (s->dhcp_retry_on_carrier && !s->dhcp_requested) {
        s->dhcp_retry_on_carrier = false;
        s->dhcp_requested = true;
        s->dhcp_fallback_done = false;
        if (net_start_dhcp_client(s, "carrier restored after DHCP fallback") == NET_OK) {
            s->link_stats.dhcp_carrier_restarts++;
        }
    } else if (s->dhcp_requested && !s->dhcp_started) {
        (void)net_start_dhcp_client(s, "after link-ready");
    } else if (s->dhcp_requested && s->dhcp_started) {
        /*
         * lwIP is now re-confirming a bound lease (REBOOTING) or
         * restarting discovery, and dhcp_supplied_address() reads false
         * until it is done. Without a fresh budget the fallback check
         * would measure from the original dhcp_start(), long expired
         * for a lease held a while, and drop a valid lease for the
         * static address on the first poll after the flap.
         */
        s->dhcp_start_time = sys_now();
        s->dhcp_timeout_armed = true;
    }
}

/* Core lock held. */
static void net_sync_link_state(struct net_if_slot *s) {
    if (!s->attached || s->driver == NULL || s->driver->link_status == NULL) {
        return;
    }

    bool down_seen = __atomic_exchange_n(&s->link_down_latched, false, __ATOMIC_ACQ_REL);
    bool driver_link_up = s->driver->link_status();
    bool lwip_link_up = slot_link_is_up(s);

    if (driver_link_up != lwip_link_up) {
        if (driver_link_up) {
            net_link_went_up(s, false);
        } else {
            net_link_went_down(s, false);
        }
        return;
    }

    if (driver_link_up && down_seen) {
        /* Carrier dropped and returned between two polls: replay it. */
        s->link_stats.bounces_replayed++;
        net_link_went_down(s, true);
        net_link_went_up(s, true);
    }
}

/* -------------------------------------------------------------------------- */
/* Default route and source routing (#25)                                      */
/* -------------------------------------------------------------------------- */

/*
 * Rank of a slot as the default route (higher wins; ties go to the
 * lower index, so eth0 beats usb0):
 *   4  link up and "leased": a bound DHCP lease or a static address
 *      set by net_set_static_ip_if()
 *   3  link up with some other non-zero address (DHCP-timeout fallback,
 *      the pre-DHCP placeholder)
 *   2  link up, no address
 *   1  attached, link down
 *   0  not attached
 */
static int slot_route_rank(struct net_if_slot *s) {
    if (!s->attached || s->driver == NULL || s->admin_down) {
        return 0;
    }
    if (!slot_link_is_up(s)) {
        return 1;
    }
    bool leased = s->static_configured ||
                  (s->dhcp_requested && dhcp_supplied_address(&s->netif));
    if (leased) {
        return 4;
    }
    if (!ip4_addr_isany_val(*netif_ip4_addr(&s->netif))) {
        return 3;
    }
    return 2;
}

/* Pure policy, exported for tests: index of the best slot given ranks. */
int net_route_pick(const int ranks[NET_IF_COUNT]) {
    int best = -1;
    int best_rank = 0;
    for (int i = 0; i < NET_IF_COUNT; i++) {
        if (ranks[i] > best_rank) {
            best_rank = ranks[i];
            best = i;
        }
    }
    return best;
}

/* Core lock held. */
static void net_update_default_route(void) {
    int ranks[NET_IF_COUNT];
    for (int i = 0; i < NET_IF_COUNT; i++) {
        ranks[i] = slot_route_rank(&if_slots[i]);
    }
    int pick = net_route_pick(ranks);
    if (pick == default_slot) {
        return;
    }
    default_slot = pick;
    if (pick < 0) {
        netif_set_default(NULL);
        INFO("net: default route: none");
        return;
    }
    netif_set_default(&if_slots[pick].netif);
    char gw[16];
    net_ip_to_str(if_slots[pick].netif.gw.addr, gw);
    INFO("net: default route via %s (gw %s)", if_slots[pick].name, gw);
}

/*
 * LWIP_HOOK_IP4_ROUTE_SRC (lwipopts.h). Called with src != NULL from
 * ip4_route_src() before the normal subnet search, and with src ==
 * NULL from ip4_route() after the subnet search found nothing.
 *
 *  - src is one netif's address (accepted connection, bound socket):
 *    leave through that netif while it is up, so a telnet session
 *    opened to usb0's address keeps using usb0 even when eth0 holds
 *    the default route on the same subnet.
 *  - src unbound: if the default netif's subnet holds dest, use it;
 *    otherwise lwIP's subnet search (first match) decides.
 *  - src == NULL: NULL, so lwIP falls back to netif_default.
 */
struct netif *slm_ip4_route_src(const ip4_addr_t *src, const ip4_addr_t *dest) {
    if (src == NULL || dest == NULL) {
        return NULL;
    }
    if (!ip4_addr_isany(src)) {
        for (int i = 0; i < NET_IF_COUNT; i++) {
            struct net_if_slot *s = &if_slots[i];
            if (s->attached && netif_is_up(&s->netif) &&
                netif_is_link_up(&s->netif) &&
                ip4_addr_eq(netif_ip4_addr(&s->netif), src)) {
                return &s->netif;
            }
        }
    }
    struct netif *d = netif_default;
    if (d != NULL && netif_is_up(d) && netif_is_link_up(d) &&
        !ip4_addr_isany_val(*netif_ip4_addr(d)) &&
        ip4_addr_net_eq(dest, netif_ip4_addr(d), netif_ip4_netmask(d))) {
        return d;
    }
    return NULL;
}

/* -------------------------------------------------------------------------- */
/* Statistics and RX-stall watchdog                                            */
/* -------------------------------------------------------------------------- */

/* Receive buffer for packet processing (core lock held while in use).
 * 1536 leaves room for a VLAN tag above the 1518-byte frame. */
static uint8_t rx_packet_buf[1536];

/* Ping state */
static struct {
    ping_callback_t callback;
    void *user;
    uint16_t seq;
    uint32_t addr;
    uint32_t send_time;
    bool pending;
} ping_state;

/* Default stall threshold. The original 10 s value (PR #439) was set
 * for the multi-session telnet + slm-put workload where TX is active
 * and an RX gap that long signalled heap exhaustion or a driver wedge.
 * Empirically that's too tight on a quiet listener: a Jetson on a
 * lab Ethernet sitting idle (e.g. `telemetry server start` with no
 * client connected) commonly goes 15-60 s between unicast packets,
 * and the WARN spam buried real signal during demos. Bumped to 60 s;
 * none of the target failure modes (pbuf pool out, TCP PCB out, heap
 * out, driver wedge) recover on their own, so the longer window
 * doesn't change the diagnostic outcome. For tighter bounds during
 * stress tests, use net_watchdog_set_threshold_ms(). The watchdog
 * covers RX on any interface. */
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

static bool any_link_up(void) {
    for (int i = 0; i < NET_IF_COUNT; i++) {
        if (slot_link_is_up(&if_slots[i])) {
            return true;
        }
    }
    return false;
}

static void net_watchdog_note_rx(void) {
    rx_watchdog_last_rx_ms = sys_now();
    rx_watchdog_seen_first_rx = true;
    if (rx_watchdog_alarmed) {
        rx_watchdog_alarmed = false;
        rx_watchdog_recovery_events++;
        /* One INFO line per stall→recovery edge; bounded by the
         * threshold (one line per threshold-ms while marginal). */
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
 * Diagnostic snapshot. Each field is read with a single-copy-atomic
 * load, but the snapshot as a whole is not transactional — nothing
 * branches on it; it is displayed by `netstat` and published by the
 * M3 telemetry feed.
 */
void net_watchdog_get(struct net_watchdog_snapshot *out) {
    if (!out) return;

    uint32_t now = sys_now();
    uint32_t since = rx_watchdog_seen_first_rx
                     ? (uint32_t)(now - rx_watchdog_last_rx_ms)
                     : 0u;

    out->armed                = rx_watchdog_seen_first_rx && any_link_up();
    out->alarmed              = rx_watchdog_alarmed;
    out->ms_since_last_rx     = since;
    out->stall_threshold_ms   = rx_watchdog_threshold_ms;
    out->rx_packets           = net_statistics.rx_packets;
    out->rx_dropped           = net_statistics.rx_dropped;
    out->rx_no_buffers        = net_statistics.rx_no_buffers;
    out->stall_events         = rx_watchdog_stall_events;
    out->recovery_events      = rx_watchdog_recovery_events;

    /* `lwip_stats.memp[i]` slots are NULL until `memp_init` runs as
     * part of `lwip_init`. Treat NULL as "0/0" so a snapshot before
     * net_init does not data-abort. */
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
     * has its own DHCP timeout machinery). Don't fire while every
     * link is down — no RX is expected. */
    if (!rx_watchdog_seen_first_rx) return;
    if (!any_link_up()) return;
    if (rx_watchdog_alarmed) return;

    uint32_t since = (uint32_t)(sys_now() - rx_watchdog_last_rx_ms);
    if (since < rx_watchdog_threshold_ms) return;

    rx_watchdog_alarmed = true;
    rx_watchdog_stall_events++;

    struct net_watchdog_snapshot snap;
    net_watchdog_get(&snap);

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
 * Send a packet via the netif's driver. The chain is copied once into
 * a contiguous frame (drivers take a flat buffer and copy it into
 * their own TX buffer).
 */
static err_t slm_netif_output(struct netif *netif, struct pbuf *p) {
    struct net_if_slot *s = slot_of_netif(netif);

    if (!p) {
        return ERR_ARG;
    }
    if (s == NULL || s->driver == NULL) {
        return ERR_IF;
    }

    /* Scatter-gather path (#25): hand the chain over without a copy. */
    if (s->driver->send_sg != NULL && p->tot_len <= 1518u) {
        struct net_tx_seg segs[NET_TX_MAX_SEGS];
        unsigned n = 0;
        bool fits = true;
        for (struct pbuf *q = p; q != NULL; q = q->next) {
            if (q->len == 0) {
                continue;
            }
            if (n == NET_TX_MAX_SEGS) {
                fits = false;
                break;
            }
            segs[n].data = q->payload;
            segs[n].len = q->len;
            n++;
        }
        if (fits && n > 0) {
            if (s->dtr_armed) {
                uint8_t head[600];
                u16_t got = pbuf_copy_partial(p, head, sizeof(head), 0);
                slot_dhcp_trace(s, head, got, true);
            }
            /* Hold the chain before the driver can complete it: a
             * fast tx_reap() inside send_sg would otherwise release a
             * reference not yet taken. */
            pbuf_ref(p);
            int ret = s->driver->send_sg(segs, n, p->tot_len, p);
            if (ret != NET_TX_HELD) {
                pbuf_free(p);
            }
            if (ret == NET_E_BUSY) {
                net_statistics.tx_busy++;
                s->stats.tx_busy++;
                return ERR_MEM;
            }
            if (ret == NET_E_LINK_DOWN) {
                net_statistics.tx_no_carrier++;
                s->stats.tx_no_carrier++;
                return ERR_IF;
            }
            if (ret < 0) {
                net_statistics.tx_errors++;
                s->stats.tx_errors++;
                return ERR_IF;
            }
            net_statistics.tx_packets++;
            net_statistics.tx_bytes += p->tot_len;
            s->stats.tx_packets++;
            s->stats.tx_bytes += p->tot_len;
            return ERR_OK;
        }
    }

    uint8_t tx_buf[1518];
    uint16_t len = 0;

    for (struct pbuf *q = p; q != NULL; q = q->next) {
        if (len + q->len > sizeof(tx_buf)) {
            net_statistics.tx_errors++;
            s->stats.tx_errors++;
            return ERR_BUF;
        }
        memcpy(tx_buf + len, q->payload, q->len);
        len += q->len;
    }

    if (s->dtr_armed) {
        slot_dhcp_trace(s, tx_buf, len, true);
    }
    int ret = s->driver->send(tx_buf, len);
    if (ret == NET_E_BUSY) {
        /* A full TX ring is transient, not an error: ERR_MEM lets TCP
         * keep the segment queued and UDP callers retry. */
        net_statistics.tx_busy++;
        s->stats.tx_busy++;
        return ERR_MEM;
    }
    if (ret == NET_E_LINK_DOWN) {
        /* No carrier: dropped, not a fault. TCP retries from its RTO
         * timer, UDP callers see the error; nothing loops on it. */
        net_statistics.tx_no_carrier++;
        s->stats.tx_no_carrier++;
        return ERR_IF;
    }
    if (ret < 0) {
        net_statistics.tx_errors++;
        s->stats.tx_errors++;
        return ERR_IF;
    }

    net_statistics.tx_packets++;
    net_statistics.tx_bytes += len;
    s->stats.tx_packets++;
    s->stats.tx_bytes += len;
    return ERR_OK;
}

/*
 * DHCP bind announcer (issue #201).
 *
 * Prints a one-line INFO whenever dhcp_supplied_address() transitions
 * false → true. Polled from net_poll() rather than via
 * netif_set_status_callback because lwIP suppresses the callback when
 * the bound IP equals the prior static IP — common under QEMU SLIRP.
 * Core lock held.
 */
static void net_check_dhcp_bind_transition(struct net_if_slot *s) {
    bool bound_now = dhcp_supplied_address(&s->netif) != 0;
    if (bound_now && !s->last_was_bound) {
        char ip[16], gw[16], nm[16];
        net_ip_to_str(s->netif.ip_addr.addr, ip);
        net_ip_to_str(s->netif.gw.addr,      gw);
        net_ip_to_str(s->netif.netmask.addr, nm);
        s->bound_us = net_now_us();
        INFO("DHCP bound on %s: IP=%s GW=%s Mask=%s", s->name, ip, gw, nm);
        s->dhcp_bind_count++;
    }
    s->last_was_bound = bound_now;
}

uint32_t net_get_dhcp_bind_count_if(int idx) {
    struct net_if_slot *s = slot_at(idx);
    return s ? s->dhcp_bind_count : 0;
}

/* Boot-clock time of the last DHCP bind on idx (#25 boot timing), 0 if none. */
uint64_t net_get_dhcp_bound_us_if(int idx) {
    struct net_if_slot *s = slot_at(idx);
    if (s == NULL) {
        return 0;
    }
    sys_prot_t lev = lwip_core_lock();
    uint64_t us = s->bound_us;
    lwip_core_unlock(lev);
    return us;
}

uint32_t net_get_dhcp_bind_count(void) {
    uint32_t n = 0;
    for (int i = 0; i < NET_IF_COUNT; i++) {
        n += if_slots[i].dhcp_bind_count;
    }
    return n;
}

/* Map NET_DRV_F_* offloads onto lwIP's per-netif checksum control. */
static void slot_apply_checksum_ctrl(struct net_if_slot *s) {
#if LWIP_CHECKSUM_CTRL_PER_NETIF
    uint32_t f = s->driver ? s->driver->features : 0;
    u16_t flags = NETIF_CHECKSUM_ENABLE_ALL;
    if (f & NET_DRV_F_TX_CSUM_IP)  flags &= (u16_t)~NETIF_CHECKSUM_GEN_IP;
    if (f & NET_DRV_F_TX_CSUM_TCP) flags &= (u16_t)~NETIF_CHECKSUM_GEN_TCP;
    if (f & NET_DRV_F_TX_CSUM_UDP) flags &= (u16_t)~NETIF_CHECKSUM_GEN_UDP;
    if (f & NET_DRV_F_RX_CSUM_IP)  flags &= (u16_t)~NETIF_CHECKSUM_CHECK_IP;
    if (f & NET_DRV_F_RX_CSUM_TCP) flags &= (u16_t)~NETIF_CHECKSUM_CHECK_TCP;
    if (f & NET_DRV_F_RX_CSUM_UDP) flags &= (u16_t)~NETIF_CHECKSUM_CHECK_UDP;
    NETIF_SET_CHECKSUM_CTRL(&s->netif, flags);
#else
    (void)s;
#endif
}

/**
 * lwIP netif init callback (from netif_add, core lock held).
 */
static err_t slm_netif_init(struct netif *netif) {
    struct net_if_slot *s = slot_of_netif(netif);

    s->driver->get_mac(netif->hwaddr);
    netif->hwaddr_len = 6;
    netif->name[0] = s->lwip_name[0];
    netif->name[1] = s->lwip_name[1];
    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP |
                   NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    if (s->driver->link_status()) {
        netif->flags |= NETIF_FLAG_LINK_UP;
    }
    netif->output = etharp_output;
    netif->linkoutput = slm_netif_output;
    slot_apply_checksum_ctrl(s);

    INFO("Network interface initialized: %s (%s)", s->name,
         s->driver->name ? s->driver->name : "?");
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
/* Attach / detach                                                             */
/* -------------------------------------------------------------------------- */

/* Set by the first attach of a boot: that netif gets the static
 * placeholder/fallback address (the pre-#25 single-netif behaviour);
 * later netifs start unconfigured so two netifs never share the
 * fallback address and route. */
static bool fallback_addr_claimed;

/*
 * Attach a slot whose driver init() already succeeded: netif_add,
 * bring it up and arm DHCP. Core lock held.
 */
static int slot_attach_locked(struct net_if_slot *s) {
    ip4_addr_t ipaddr, netmask, gateway;
    /* eth0 gets the placeholder whenever it has a driver, even if usb0
     * happens to finish attaching first (both attach concurrently at
     * boot on Jetson). */
    if (!fallback_addr_claimed &&
        (s == &if_slots[NET_IF_ETH] || if_slots[NET_IF_ETH].driver == NULL)) {
        IP4_ADDR(&ipaddr, 10, 0, 2, 15);     /* QEMU user-mode default guest IP */
        IP4_ADDR(&netmask, 255, 255, 255, 0);
        IP4_ADDR(&gateway, 10, 0, 2, 2);     /* QEMU user-mode gateway */
        fallback_addr_claimed = true;
    } else {
        ip4_addr_set_zero(&ipaddr);
        ip4_addr_set_zero(&netmask);
        ip4_addr_set_zero(&gateway);
    }

    /* netif_add() returns NULL on init-callback failure or internal
     * lwIP state errors. */
    if (netif_add(&s->netif, &ipaddr, &netmask, &gateway, s,
                  slm_netif_init, ethernet_input) == NULL) {
        ERROR("Failed to add network interface %s", s->name);
        return NET_E_GENERIC;
    }
    netif_set_up(&s->netif);

    s->static_ip_fallback = ipaddr.addr;
    s->static_nm_fallback = netmask.addr;
    s->static_gw_fallback = gateway.addr;
    s->static_configured = false;
    s->dhcp_requested = false;
    s->dhcp_started = false;
    s->dhcp_timeout_armed = false;
    s->dhcp_fallback_done = false;
    s->dhcp_retry_on_carrier = false;
    s->last_was_bound = false;
    s->attached = true;

    char ip_str[16], gw_str[16], nm_str[16];
    net_ip_to_str(ipaddr.addr, ip_str);
    net_ip_to_str(gateway.addr, gw_str);
    net_ip_to_str(netmask.addr, nm_str);
    INFO("Network configured: %s IP=%s GW=%s Mask=%s", s->name, ip_str, gw_str, nm_str);

    /* Auto-start DHCP (issue #197), on every interface (#25). Gated
     * on NET_DHCP_AT_BOOT (CMake option, default ON). Non-blocking:
     * lwIP runs the handshake in the background while net_poll() is
     * called. No carrier: deferred to the first link up, and the
     * fallback budget starts only when DHCP actually starts. */
#if defined(NET_DHCP_AT_BOOT)
    s->dhcp_requested = true;
    if (slot_link_is_up(s)) {
        if (net_start_dhcp_client(s, "at boot") == NET_OK) {
            INFO("DHCP auto-start armed on %s (timeout %u ms)", s->name, dhcp_timeout_ms);
        }
    } else {
        INFO("DHCP auto-start on %s deferred until link-ready (timeout %u ms)",
             s->name, dhcp_timeout_ms);
    }
#endif
    net_update_default_route();
    return NET_OK;
}

/* Detach a slot: release DHCP, remove the netif. Core lock held. */
static void slot_detach_locked(struct net_if_slot *s) {
    if (!s->attached) {
        return;
    }
    /* dhcp_release_and_stop on a netif that never ran DHCP is a no-op
     * in lwIP, so this is safe after a static fallback too. */
    if (s->dhcp_started) {
        dhcp_release_and_stop(&s->netif);
    }
    dhcp_cleanup(&s->netif);
    s->dhcp_started = false;
    s->dhcp_requested = false;
    s->dhcp_timeout_armed = false;
    s->dhcp_fallback_done = false;
    s->dhcp_retry_on_carrier = false;  /* #25: no DHCP restart on carrier across a detach */
    s->last_was_bound = false;
    s->static_configured = false;
    netif_set_down(&s->netif);
    netif_remove(&s->netif);
    s->attached = false;
    if (s->static_ip_fallback != 0) {
        fallback_addr_claimed = false;
    }
    if (default_slot == (int)(s - if_slots)) {
        default_slot = -1;
    }
    net_update_default_route();
    INFO("Network interface %s detached", s->name);
}

/*
 * Initialise the drivers of registered, unattached slots and attach
 * them. Driver init() runs outside the core lock (it can be slow and
 * touches no lwIP state). Returns the number of slots attached by
 * this call.
 */
static int net_attach_pending(void) {
    int attached = 0;
    for (int i = 0; i < NET_IF_COUNT; i++) {
        struct net_if_slot *s = &if_slots[i];
        /* Claim the slot under the core lock: net_init (shell) and
         * net_poll (net_pump, or a shell loop) can both get here, and a
         * driver's init() must run exactly once per attach. A caller
         * that finds the slot claimed leaves it to the claimant. */
        sys_prot_t lev = lwip_core_lock();
        const struct net_driver *drv = s->driver;
        if (drv == NULL || s->attached || s->init_failed || s->attaching) {
            lwip_core_unlock(lev);
            continue;
        }
        s->attaching = true;
        lwip_core_unlock(lev);

        /* The driver's init() can fail for several reasons — device not
         * present, feature negotiation rejected, OOM. The contract
         * collapses all of them into <0. Runs outside the core lock. */
        int rc = drv->init();

        lev = lwip_core_lock();
        if (rc < 0) {
            ERROR("Failed to initialize network driver: %s", drv->name);
            s->init_failed = true;
            s->init_rc = rc;
            s->init_failed_drv = drv;
        } else if (s->driver == drv && !s->attached && net_initialized &&
                   slot_attach_locked(s) == NET_OK) {
            attached++;
        }
        s->attaching = false;
        lwip_core_unlock(lev);
    }
    return attached;
}

/*
 * What net_init returns when no interface attached (#1347): the init()
 * codes of the drivers that failed. NET_E_LINK_DOWN when every one of
 * them reported no link at init (a NIC with no carrier: no cable, or the
 * switch port down), so a caller can tell that apart from a driver that
 * failed; NET_E_GENERIC otherwise, and for an empty list. Pure, so the
 * test kernel checks it without a NIC.
 */
int net_init_failure_code(const int *rcs, int n) {
    if (rcs == NULL || n <= 0) {
        return NET_E_GENERIC;
    }
    for (int i = 0; i < n; i++) {
        if (rcs[i] != NET_E_LINK_DOWN) {
            return NET_E_GENERIC;
        }
    }
    return NET_E_LINK_DOWN;
}

/* True once lwip_init() has run (it runs once per boot, inside the
 * first net_init, before any driver attaches). The loopback interface
 * exists from then on, even when no NIC attached. */
bool net_stack_initialized(void) {
    return lwip_subsystem_initialized;
}

/* Runs lwip_init() if it has not run in this boot; true when this call
 * ran it. net_init is the caller in an image; a test that needs lwIP's
 * buffers (a pbuf) before any net_init calls it too. No interface is
 * attached here. */
bool net_stack_init_once(void) {
    sys_prot_t lev = lwip_core_lock();
    bool ran = !lwip_subsystem_initialized;
    if (ran) {
        lwip_init();
        lwip_subsystem_initialized = true;
    }
    lwip_core_unlock(lev);
    return ran;
}

/* Test hook: the attach step net_init / net_poll run. */
int net_test_attach_pending(void) {
    return net_attach_pending();
}

/* True while some caller is inside a driver init() for an attach. */
static bool any_attach_in_progress(void) {
    sys_prot_t lev = lwip_core_lock();
    bool busy = false;
    for (int i = 0; i < NET_IF_COUNT; i++) {
        busy = busy || if_slots[i].attaching;
    }
    lwip_core_unlock(lev);
    return busy;
}

/* -------------------------------------------------------------------------- */
/* Public API Implementation                                                   */
/* -------------------------------------------------------------------------- */

/*
 * Listen-pcb owners across net_shutdown / net_init (#1415).
 *
 * Rule: only a listener's owner ever frees it. net_shutdown asks each
 * owner below to close its own listen pcb (which clears the owner's
 * pointer in the same call), remembers the port of every one that was
 * listening, and net_init re-creates those listeners through the
 * owner's normal start path. The net layer never tcp_close()s a listen
 * pcb it does not own: before #1415 a defensive walk closed whatever
 * was left, which freed sshd's listener while sshd kept the pointer,
 * and a later `sshd stop` closed the slot lwIP had reused for iperf3d.
 *
 * A new service that keeps a listen pcb must get a row here, or
 * net_shutdown reports it ("listen pcb on port N has no owner row")
 * and leaves it open; it is then left listening, not freed.
 */
struct net_listen_service {
    const char *name;
    bool     (*running)(void);
    uint16_t (*port)(void);
    void     (*release)(void);           /* owner closes its listener */
    int      (*restore)(uint16_t port);  /* NULL: net_init does not restart it */
};

static bool iperf3d_svc_running(void)
{
    struct iperf3d_status st;
    iperf3d_get_status(&st);
    return st.listening;
}

static uint16_t iperf3d_svc_port(void)
{
    struct iperf3d_status st;
    iperf3d_get_status(&st);
    return st.listening ? st.port : 0;
}

static bool bulk_svc_running(void)
{
    struct bulk_status st;
    bulk_get_status(&st);
    return st.listening;
}

static uint16_t bulk_svc_port(void)
{
    struct bulk_status st;
    bulk_get_status(&st);
    return st.listening ? st.port : 0;
}

static const struct net_listen_service net_listen_services[] = {
    { "telnetd",   tcp_shell_server_running, tcp_shell_server_port,
      tcp_shell_server_stop, tcp_shell_server_start },
    { "telemetryd", tcp_telemetry_server_running, tcp_telemetry_server_port,
      tcp_telemetry_server_stop, tcp_telemetry_server_start },
    { "iperf3d",   iperf3d_svc_running, iperf3d_svc_port,
      iperf3d_stop, iperf3d_start },
    /* bulk's listener is armed per transfer (`bulk listen <size>`,
     * sized store): stopped here, re-armed by the operator. */
    { "bulk",      bulk_svc_running, bulk_svc_port,
      bulk_xfer_stop, NULL },
#if defined(NET_SSHD)
    /* Listener only: sessions are aborted below and close themselves: one
     * in the shell at its next read or write, one before login at its
     * next look, also while its password check waits for a turn (sshd.c
     * conn_end_reason, SSHD_END_TRANSPORT). */
    { "sshd",      sshd_listening, sshd_listen_port,
      sshd_release_listener, sshd_start },
#endif
};

#define NET_LISTEN_SERVICE_COUNT \
    ((int)(sizeof(net_listen_services) / sizeof(net_listen_services[0])))

/* Port each service listened on at the last net_shutdown (0: none). */
static uint16_t net_listen_restore_port[NET_LISTEN_SERVICE_COUNT];
/* Listen pcbs net_shutdown found with no owner row (left open). */
static uint32_t net_unowned_listeners_last;

int net_listen_service_count(void)
{
    return NET_LISTEN_SERVICE_COUNT;
}

const char *net_listen_service_name(int i)
{
    if (i < 0 || i >= NET_LISTEN_SERVICE_COUNT) {
        return NULL;
    }
    return net_listen_services[i].name;
}

uint32_t net_shutdown_unowned_listeners(void)
{
    return net_unowned_listeners_last;
}

/* net_init, after a successful attach: restart what net_shutdown
 * stopped, on the same port. Task context, no lwIP lock held (each
 * start takes it; sshd_start does crypto setup outside it). */
static void net_restore_listen_services(void)
{
    for (int i = 0; i < NET_LISTEN_SERVICE_COUNT; i++) {
        const struct net_listen_service *svc = &net_listen_services[i];
        uint16_t port = net_listen_restore_port[i];
        net_listen_restore_port[i] = 0;
        if (port == 0 || svc->restore == NULL || svc->running()) {
            continue;
        }
        int rc = svc->restore(port);
        if (rc == 0) {
            INFO("net: %s listening again on port %u", svc->name, (unsigned)port);
        } else {
            WARN("net: %s did not restart on port %u (rc=%d)",
                 svc->name, (unsigned)port, rc);
        }
    }
}

int net_init(void) {
    if (net_initialized) {
        return 0;
    }

    INFO("Initializing network subsystem...");

    bool any = false;
    for (int i = 0; i < NET_IF_COUNT; i++) {
        if (if_slots[i].driver != NULL) {
            any = true;
            if_slots[i].init_failed = false;
        }
    }
    if (!any) {
        ERROR("No network driver registered");
        return NET_E_NO_DRIVER;
    }

    /* lwIP state from here to net_initialized is touched under the
     * core lock (#1065): a re-init after net_shutdown runs from the
     * shell while net_pump is alive. lwIP subsystem init runs exactly
     * once per boot; re-running it would orphan allocations that
     * survived a teardown. */
    sys_prot_t init_lev = lwip_core_lock();
    if (net_stack_init_once()) {
        INFO("lwIP %s initialized", LWIP_VERSION_STRING);
    } else {
        INFO("lwIP subsystem already initialized — re-attaching netifs only");
    }

    /* Create raw PCB for ping replies */
    if (ping_pcb == NULL) {
        ping_pcb = raw_new(IP_PROTO_ICMP);
        if (ping_pcb) {
            raw_recv(ping_pcb, ping_recv, NULL);
            raw_bind(ping_pcb, IP_ADDR_ANY);
        }
    }
    net_initialized = true;
    lwip_core_unlock(init_lev);

    /* Attach every registered driver. net_initialized is already true,
     * so net_pump may run between these statements; attach takes the
     * core lock itself. */
    int n = net_attach_pending();
    /* net_pump may have claimed a slot first (it polls as soon as
     * net_initialized is set): wait for its attach to finish rather
     * than reporting "nothing attached". */
    for (int w = 0; w < 5000 && any_attach_in_progress(); w++) {
        sleep_ms(1);
    }
    if (n == 0) {
        bool attached = false;
        for (int i = 0; i < NET_IF_COUNT; i++) {
            attached = attached || if_slots[i].attached;
        }
        if (!attached) {
            sys_prot_t lev = lwip_core_lock();
            net_initialized = false;
            if (ping_pcb != NULL) {
                raw_remove(ping_pcb);
                ping_pcb = NULL;
            }
            int rcs[NET_IF_COUNT];
            int nfail = 0;
            for (int i = 0; i < NET_IF_COUNT; i++) {
                if (if_slots[i].driver != NULL && if_slots[i].init_failed) {
                    rcs[nfail++] = if_slots[i].init_rc;
                }
            }
            lwip_core_unlock(lev);
            /* The restore ports stay recorded for the next net_init. */
            return net_init_failure_code(rcs, nfail);
        }
    }
    net_restore_listen_services();
    return 0;
}

void net_unregister_class(enum net_if_class cls) {
    struct net_if_slot *s = slot_at((int)cls);
    if (s == NULL) {
        return;
    }
    sys_prot_t lev = lwip_core_lock();
    slot_detach_locked(s);
    s->driver = NULL;
    s->init_failed = false;
    s->init_failed_drv = NULL;
    lwip_core_unlock(lev);
}

/*
 * Walk a `struct tcp_pcb` list (tcp_active_pcbs / tcp_tw_pcbs) and
 * tcp_abort each entry. Captures `next` before each abort because
 * tcp_abort frees the pcb synchronously.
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
 * except the one-shot `lwip_init()` call.
 *
 * Sequence: each listen-pcb owner in net_listen_services closes its own
 * listener (and its port is recorded so net_init restarts it, #1415),
 * abort every other TCP PCB (listen pcbs with no owner row are left
 * open, never freed), drop the ping raw pcb, release DHCP and remove every
 * netif, reset the RX-stall watchdog, clear net_initialized. Drivers
 * stay registered; their rings are not reset, and frames keep arriving
 * but are dropped at the lwIP boundary until `net start`.
 *
 * Calling this from a TCP shell session aborts that session's own PCB.
 * Returns 0 (idempotent).
 */
int net_shutdown(void) {
    if (!net_initialized) {
        return 0;
    }

    INFO("Shutting down network subsystem...");

    sys_prot_t lev = lwip_core_lock();

    /* Each listen-pcb owner closes its own listener (clearing its
     * pointer in the same call); net_init re-creates the ones that
     * were listening (#1415, net_listen_services above). The release
     * functions also end their service's transfers and sessions where
     * that is safe (iperf3d, bulk, telemetry); sessions they leave are
     * aborted below and reach their owners through tcp_err. */
    for (int i = 0; i < NET_LISTEN_SERVICE_COUNT; i++) {
        const struct net_listen_service *svc = &net_listen_services[i];
        net_listen_restore_port[i] = svc->running() ? svc->port() : 0;
        svc->release();
    }

    abort_tcp_pcb_list(tcp_active_pcbs);
    abort_tcp_pcb_list(tcp_tw_pcbs);

    /* A listen pcb still here has no owner row. Leave it open: closing
     * it would free memory its owner still points at (#1415), while a
     * listener bound to the any-address stays valid across netif
     * removal and accepts again after net_init. */
    net_unowned_listeners_last = 0;
    for (struct tcp_pcb_listen *pcb = tcp_listen_pcbs.listen_pcbs;
         pcb != NULL; pcb = pcb->next) {
        net_unowned_listeners_last++;
        WARN("net_shutdown: listen pcb on port %u has no owner row; left open",
             (unsigned)pcb->local_port);
    }

    if (ping_pcb != NULL) {
        raw_remove(ping_pcb);
        ping_pcb = NULL;
    }

    for (int i = 0; i < NET_IF_COUNT; i++) {
        slot_detach_locked(&if_slots[i]);
    }
    fallback_addr_claimed = false;

    lwip_core_unlock(lev);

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
 * Submit one Ethernet frame received on slot `s` to lwIP. Allocates a
 * pbuf chain from PBUF_POOL, copies with pbuf_take (handles chained
 * slots for frames > PBUF_POOL_BUFSIZE, the #581 root cause), updates
 * RX statistics, and routes through the netif's input.
 *
 * Returns the bytes input on success (== len), or -1 on any failure
 * (pool exhausted, take failed, netif input rejected), counting each
 * failure in rx_dropped.
 */
static int slot_input_frame(struct net_if_slot *s, const uint8_t *frame, size_t len)
{
    /* Core lock held across alloc + input: tcp callbacks fired from
     * the netif input mutate pcb state that task-context tcp_write
     * callers touch under the same lock. */
    sys_prot_t lev = lwip_core_lock();
    if (!s->attached) {
        net_statistics.rx_dropped++;
        lwip_core_unlock(lev);
        return -1;
    }
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
    if (!p) {
        net_statistics.rx_dropped++;
        s->stats.rx_dropped++;
        lwip_core_unlock(lev);
        return -1;
    }
    if (pbuf_take(p, frame, (u16_t)len) != ERR_OK) {
        pbuf_free(p);
        net_statistics.rx_dropped++;
        s->stats.rx_dropped++;
        lwip_core_unlock(lev);
        return -1;
    }
    net_statistics.rx_packets++;
    net_statistics.rx_bytes += len;
    s->stats.rx_packets++;
    s->stats.rx_bytes += len;

    /* Watchdog liveness: a frame reached the netif boundary. */
    net_watchdog_note_rx();
    if (s->dtr_armed) {
        slot_dhcp_trace(s, frame, len, false);
    }

    /* ethernet_input consumes the pbuf on ERR_OK; free it otherwise. */
    if (s->netif.input(p, &s->netif) != ERR_OK) {
        pbuf_free(p);
        net_statistics.rx_dropped++;
        s->stats.rx_dropped++;
        lwip_core_unlock(lev);
        return -1;
    }
    lwip_core_unlock(lev);
    return (int)len;
}

/*
 * Hand a pbuf the driver already filled (the direct RX path) to lwIP.
 * Core lock held by the caller (net_poll). Consumes p. The counters use
 * the pbuf's own length, so a missing pbuf_realloc (lwIP would see the
 * full 1536-byte buffer) shows in rx_bytes (test_net_rx_direct_path).
 */
static void slot_input_pbuf(struct net_if_slot *s, struct pbuf *p)
{
    size_t len = p->tot_len;
    net_statistics.rx_packets++;
    net_statistics.rx_bytes += len;
    s->stats.rx_packets++;
    s->stats.rx_bytes += len;
    net_watchdog_note_rx();
    if (s->dtr_armed) {
        slot_dhcp_trace(s, (const uint8_t *)p->payload, len, false);
    }
    if (s->netif.input(p, &s->netif) != ERR_OK) {
        pbuf_free(p);
        net_statistics.rx_dropped++;
        s->stats.rx_dropped++;
    }
}

/*
 * RX path (#25). direct (default): net_poll allocates a pool pbuf big
 * enough for any frame (PBUF_POOL_BUFSIZE, one pbuf) and the driver's
 * recv() copies the frame straight into it: one copy per frame from the
 * driver's DMA buffer. copy (the r1-r3 path): recv() into the static
 * rx_packet_buf, then pbuf_take() into a pool pbuf: two copies. The copy
 * path still runs with `net rx copy`, when a pool pbuf is smaller than a
 * frame, and when the pool is empty (the frame is then dropped there,
 * counted in rx_dropped, so the driver ring keeps moving).
 *
 * The driver API has no "frame pending" op, so the direct path allocates
 * before it knows whether a frame is waiting: an idle poll costs one
 * pbuf_alloc/pbuf_free pair per interface. While the pool is empty,
 * pbuf_pool_err (watchdog snapshot) counts one failure per drain-loop
 * pass per attached interface, idle or not, plus one per dropped frame
 * (slot_input_frame's own allocation; those frames are also counted in
 * rx_dropped). It is not a count of lost frames.
 * Tests: test_net_rx_direct_path (test_net.c).
 */
static volatile bool rx_direct = true;

void net_rx_set_direct(bool direct)
{
    rx_direct = direct;
}

bool net_rx_get_direct(void)
{
    return rx_direct;
}

/* Primary-interface form, kept for the test injector and older callers. */
int net_input_frame_into_stack(const uint8_t *frame, size_t len)
{
    struct net_if_slot *s = slot_at(net_primary_iface());
    if (s == NULL) {
        net_statistics.rx_dropped++;
        return -1;
    }
    return slot_input_frame(s, frame, len);
}

/*
 * Test-only RX injector (primary interface). Bypasses the driver's
 * recv path and its buffer cap so tests can drive lwIP with frames
 * longer than PBUF_POOL_BUFSIZE; shares slot_input_frame with the copy
 * RX path (`net rx copy` and the direct path's fallback).
 */
int net_test_inject_rx_frame(const uint8_t *frame, size_t len)
{
    return net_input_frame_into_stack(frame, len);
}

/* Test-only: frames net_poll took through the copy RX path on slot idx. */
uint64_t net_test_rx_copy_frames(int idx)
{
    struct net_if_slot *s = slot_at(idx);
    return s ? s->rx_copy_frames : 0;
}

/* Test-only: inject into a named interface slot. */
int net_test_inject_rx_frame_if(int idx, const uint8_t *frame, size_t len)
{
    struct net_if_slot *s = slot_at(idx);
    if (s == NULL) {
        return -1;
    }
    return slot_input_frame(s, frame, len);
}

/*
 * Test-only: drive the same pbuf_alloc + pbuf_take pair the copy RX
 * path (`net rx copy` and the direct path's fallback) uses, then read
 * the assembled chain back into
 * `dest` for byte comparison (#585: catches a regression that fills
 * only the first pool slot). Returns bytes copied, -1 if alloc or
 * take failed, -2 if `dest_len < len`.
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
     * registered. Once a USB device has enumerated, retry the CDC-ECM
     * probe so the class driver can bind (idempotent once bound), and
     * attach any driver registered since net_init (#25: usb0 joins a
     * running eth0). All three run outside the lwIP core lock
     * (enumeration and driver init are slow and must not run
     * IRQs-off); a reentrancy flag keeps a second net_poll caller
     * (the shell's ping loop, net_http_get_file) out while the first
     * is mid-way. Test-and-set under irq_save is atomic: every caller
     * is pinned to CPU 0 (see kernel/net/sys_arch.c).
     */
    {
        static bool usb_poll_active;
        sys_prot_t lev = lwip_core_lock();
        bool enter = !usb_poll_active;
        usb_poll_active = true;
        lwip_core_unlock(lev);
        if (enter) {
            (void)usb_core_hotplug_poll();
            (void)cdc_ecm_probe_and_register();
            if (net_initialized) {
                (void)net_attach_pending();
            }
            usb_poll_active = false;
        }
    }

    lua_slm_poll_closed_sessions();
    session_reap_poll();        /* what killed sessions left (#1802) */

    if (!net_initialized) {
        return;
    }

    /* Everything from here to the watchdog runs under the lwIP core
     * lock (#1065): the driver ops (recv fills a pool pbuf on the
     * direct path or the shared static rx_packet_buf on the copy path;
     * send runs inside lwIP's linkoutput under the same lock), lwIP
     * input and timers, DHCP/ping state, and the per-session TX
     * drains. Nothing in here sleeps or yields. */
    sys_prot_t core = lwip_core_lock();

    for (int i = 0; i < NET_IF_COUNT; i++) {
        struct net_if_slot *s = &if_slots[i];
        const struct net_driver *drv = s->driver;
        if (!s->attached || drv == NULL) {
            continue;
        }

        /* Drain TX completions first (#204). Optional op. */
        if (drv->tx_reap) {
            drv->tx_reap();
        }

        if (s->admin_down) {
            /* Interface administratively down: keep the driver's ring
             * moving, hand nothing to lwIP. */
            while (drv->recv(rx_packet_buf, sizeof(rx_packet_buf)) > 0) {
            }
            continue;
        }

        net_sync_link_state(s);

        /* Drain every frame the driver has buffered, not just one
         * (#581 throughput follow-up): single-recv-per-tick capped
         * the RX rate at the pump cadence. pbuf alloc can fail
         * mid-loop; the frame is counted in rx_dropped and the loop
         * goes on (the driver's slot is already consumed). */
        for (;;) {
            struct pbuf *p = NULL;
            if (rx_direct) {
                p = pbuf_alloc(PBUF_RAW, (u16_t)sizeof(rx_packet_buf), PBUF_POOL);
                if (p != NULL && p->next != NULL) {
                    pbuf_free(p);   /* pool pbufs smaller than a frame: copy path */
                    p = NULL;
                }
            }
            if (p != NULL) {
                int len = drv->recv(p->payload, p->len);
                if (len <= 0) {
                    pbuf_free(p);
                    break;   /* nothing more buffered; wait for next tick */
                }
                pbuf_realloc(p, (u16_t)len);
                slot_input_pbuf(s, p);
                continue;
            }
            int len = drv->recv(rx_packet_buf, sizeof(rx_packet_buf));
            if (len <= 0) {
                break;   /* nothing more buffered; wait for next tick */
            }
            s->rx_copy_frames++;
            slot_input_frame(s, rx_packet_buf, (size_t)len);
        }
    }

    /* Deliver frames queued on the loopback netif (127.0.0.1, and a
     * packet sent to one of this board's own addresses), #1347. */
    netif_poll_all();

    /* Process lwIP timers */
    sys_check_timeouts();

    /* DHCP auto-start timeout fallback (issue #197) and bind
     * announcements (issue #201), per interface. */
    for (int i = 0; i < NET_IF_COUNT; i++) {
        if (if_slots[i].attached) {
            slot_dhcp_check_timeout(&if_slots[i]);
            net_check_dhcp_bind_transition(&if_slots[i]);
        }
    }

    /* #25: pick the default route after carrier and DHCP changes. */
    net_update_default_route();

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
     * Must stay inside the core lock: its between-publish drains
     * re-enter tcp_telemetry_server_poll(). */
    admin_telemetry_periodic_pump(sys_now());

    /* iperf3 server and bulk transfer (#25): feed their senders,
     * finish replies. No-ops when idle. */
    iperf3d_poll();
    bulk_xfer_poll();

    /* RX-stall watchdog. Inside the core lock: a caller preempted
     * between sys_now() and last_rx while net_pump records a newer
     * last_rx would see the subtraction wrap (#1065). */
    net_watchdog_check();

    lwip_core_unlock(core);

    /* Carrier-change lines (#25), printed outside the core lock. */
    net_linklog_flush();
}

/*
 * Background task body that drives net_poll() so RX and lwIP timers
 * keep running. Spawned at TASK_PRIORITY_IDLE (kernel/src/main.c) and
 * pinned to CPU 0.
 *
 * Cadence: yield() between polls when frames arrived; task_sleep_ms(10)
 * only when the last poll was a no-op (#597: always sleeping capped
 * RX processing at ~100 Hz). task_sleep_ms, not sleep_ms: on x86-64
 * sleep_ms is a yield loop on the TSC that task_sleep_wake() cannot end,
 * so net_driver_rx_wake() would be lost there (test_pump_wake_not_lost
 * under PLATFORM=X86_64); on ARM64 sleep_ms is task_sleep_ms.
 * Safe before net_init — net_poll returns
 * early when net_initialized is false.
 */
/* The net_pump task, for net_driver_rx_wake(). Written once by the
 * pump itself; read from IRQ context. */
static struct task *net_pump_task;
static uint32_t net_rx_wakes;

void net_driver_rx_wake(void)
{
    struct task *t = __atomic_load_n(&net_pump_task, __ATOMIC_ACQUIRE);
    __atomic_fetch_add(&net_rx_wakes, 1u, __ATOMIC_RELAXED);
    if (t != NULL) {
        task_sleep_wake(t);   /* IRQ-safe (irqsave sleep-queue lock) */
    }
}

/* A NET_TX_HELD frame is done (driver tx_reap, core lock held). */
void net_driver_tx_release(void *token)
{
    if (token != NULL) {
        pbuf_free((struct pbuf *)token);
    }
}

/* Test hook: make `t` the task net_driver_rx_wake() wakes (test
 * kernels run no net_pump). Pass NULL to clear. */
void net_test_set_pump_task(struct task *t)
{
    __atomic_store_n(&net_pump_task, t, __ATOMIC_RELEASE);
}

uint32_t net_get_rx_wake_count(void)
{
    return __atomic_load_n(&net_rx_wakes, __ATOMIC_RELAXED);
}

/*
 * net_pump cadence (#25). Both modes are NAPI-shaped: net_poll() drains
 * each driver within its budget, and when a poll did no work the pump
 * sleeps until a NIC interrupt calls net_driver_rx_wake() (the RTL8168
 * MSI-X handler does, for RX and TX completions, and unmasks its
 * interrupt only once its RX ring is empty), with 10 ms as the backstop
 * for drivers without an interrupt and for lwIP's timers (250 ms and
 * coarser). Interrupt-less drivers that set NET_DRV_F_POLLED (usb0) also
 * get the grace window above, so the pump keeps polling for a moment
 * after their last frame instead of sleeping the whole 10 ms (#1318);
 * virtio-net (QEMU) does not set it and keeps the plain backstop.
 * A wake that lands before the pump goes
 * to sleep is not lost: task_sleep_wake() leaves TASK_FLAG_WAKEUP_PENDING
 * and the next sleep returns at once (test_pump_wake_not_lost).
 *
 *   NET_PUMP_POLL (default): poll again at once (yield) if the last poll
 *     received or sent anything, so a paced sender (iperf3 UDP -R) keeps
 *     going while it has work and sleeps when its quota is spent.
 *   NET_PUMP_WAKE: poll again at once only if the last poll received
 *     frames or an application asked (net_request_fast_poll()).
 *
 * Measured on jetson-nano-2 (docs/evidence/nic-25/slmos/c3/tuning-log.md):
 * same throughput and ping in both modes; iperf3 CPU 78.6/33.3/57.6/26.3 %
 * (TCP RX/TX, UDP RX/TX) in POLL vs 77.6/32.5/61.3/73.6 % in WAKE, whose
 * fast-poll requests spin the UDP sender. So the pump does not busy-poll
 * between packets in POLL; the CPU figure is per-packet work.
 * `net pump [wake|poll]` switches at run time.
 */
static volatile int net_pump_mode = NET_PUMP_POLL;
static volatile bool net_fast_poll_req;
static uint64_t net_pump_sleeps;
static uint64_t net_pump_yields;

/*
 * Grace window for drivers without an interrupt (NET_DRV_F_POLLED,
 * usb0; #1318). Such a driver never calls net_driver_rx_wake(), so a
 * 10 ms sleep at the first empty pass stalls it for the whole 10 ms:
 * a host->board TCP stream (one frame per ~40 us at 290 Mbit/s) overruns
 * the 4 posted RX URBs and the adapter's FIFO, and a board->host stream
 * waits up to 10 ms for each ACK with its 4 TX URBs spent. Measured on
 * jetson-nano-2 (docs/evidence/usb0-1318/): usb0 TCP host->board median
 * 40.8 Mbit/s (UEFI) / 292 (kexec), board->host 3.6 / 4.0, with 700-6500
 * retransmits per 10 s run. While the last rx/tx on a polled interface
 * is younger than grace_ms, the pump yields instead of sleeping; IRQ
 * drivers (eth0) are unaffected because only polled slots arm it.
 */
static volatile uint32_t net_pump_grace_ms = NET_PUMP_GRACE_MS_DEFAULT;
static uint64_t net_pump_grace_yields;

void net_pump_set_grace_ms(uint32_t ms)
{
    net_pump_grace_ms = ms;
}

uint32_t net_pump_get_grace_ms(void)
{
    return net_pump_grace_ms;
}

uint64_t net_pump_get_grace_yields(void)
{
    return net_pump_grace_yields;
}

bool net_pump_in_grace(uint32_t now_ms, uint32_t last_polled_activity_ms,
                       bool polled_seen, uint32_t grace_ms)
{
    if (grace_ms == 0 || !polled_seen) {
        return false;
    }
    /* Unsigned difference: correct across the 32-bit sys_now() wrap. */
    return (uint32_t)(now_ms - last_polled_activity_ms) < grace_ms;
}

/* rx + tx packet total over attached interfaces whose driver has no
 * interrupt. Runs on CPU 0 in the pump, like every other stats reader
 * there; a torn read only shifts the grace window by one pass. Not
 * static: test_netif_multi.c checks that only NET_DRV_F_POLLED
 * interfaces count. */
uint64_t net_polled_activity_count(void);
uint64_t net_polled_activity_count(void)
{
    uint64_t sum = 0;
    for (int i = 0; i < NET_IF_COUNT; i++) {
        const struct net_if_slot *s = &if_slots[i];
        if (!s->attached || s->driver == NULL ||
            (s->driver->features & NET_DRV_F_POLLED) == 0) {
            continue;
        }
        sum += s->stats.rx_packets + s->stats.tx_packets;
    }
    return sum;
}

void net_request_fast_poll(void)
{
    net_fast_poll_req = true;
}

void net_pump_set_mode(int mode)
{
    net_pump_mode = (mode == NET_PUMP_POLL) ? NET_PUMP_POLL : NET_PUMP_WAKE;
}

int net_pump_get_mode(void)
{
    return net_pump_mode;
}

void net_pump_get_counts(uint64_t *yields, uint64_t *sleeps)
{
    if (yields) {
        *yields = net_pump_yields;
    }
    if (sleeps) {
        *sleeps = net_pump_sleeps;
    }
}

void net_pump_task_entry(void *arg)
{
    (void)arg;
    uint64_t prev_rx = 0;
    uint64_t prev_tx = 0;
    uint64_t prev_polled = 0;
    uint32_t last_polled_ms = 0;
    bool polled_seen = false;
    __atomic_store_n(&net_pump_task, task_current(), __ATOMIC_RELEASE);
    /* From here on a task can be preempted mid-lwIP-call by net_pump,
     * so start checking that every raw-API call holds the core lock
     * (#1065). */
    lwip_core_check_arm(true);
    for (;;) {
        net_fast_poll_req = false;
        net_poll();
        /* Non-atomic 64-bit reads: net_pump runs only on CPU 0 and is
         * the main writer via net_poll. */
        uint64_t rx = net_statistics.rx_packets;
        uint64_t tx = net_statistics.tx_packets;
        bool again;
        if (net_pump_mode == NET_PUMP_POLL) {
            again = rx != prev_rx || tx != prev_tx;
        } else {
            again = rx != prev_rx || net_fast_poll_req;
        }
        prev_rx = rx;
        prev_tx = tx;
        uint64_t polled = net_polled_activity_count();
        if (polled != prev_polled) {
            prev_polled = polled;
            last_polled_ms = sys_now();
            polled_seen = true;
        }
        if (again) {
            net_pump_yields++;
            yield();
        } else if (net_pump_in_grace(sys_now(), last_polled_ms, polled_seen,
                                     net_pump_grace_ms)) {
            /* Interrupt-less interface was busy a moment ago: its next
             * frame or ACK is likely microseconds away (#1318). */
            net_pump_grace_yields++;
            yield();
        } else {
            net_pump_sleeps++;
            task_sleep_ms(10);   /* net_driver_rx_wake() ends it early */
        }
    }
}

int net_get_static_fallback_if(int idx, uint32_t *ip_addr) {
    struct net_if_slot *s = slot_at(idx);
    if (s == NULL || ip_addr == NULL) {
        return NET_E_INVAL;
    }
    if (!net_initialized || !s->attached) {
        return NET_E_NOT_INIT;
    }
    *ip_addr = s->static_ip_fallback;
    return 0;
}

int net_get_info_if(int idx, struct net_info *info) {
    struct net_if_slot *s = slot_at(idx);
    if (!info || s == NULL) {
        return NET_E_INVAL;
    }
    if (!net_initialized || !s->attached || s->driver == NULL) {
        return NET_E_NOT_INIT;
    }

    s->driver->get_mac(info->mac);
    info->ip_addr = s->netif.ip_addr.addr;
    info->netmask = s->netif.netmask.addr;
    info->gateway = s->netif.gw.addr;
    info->link_up = (s->netif.flags & NETIF_FLAG_LINK_UP) != 0;
    info->dhcp_enabled = s->dhcp_requested;

    if (s->dhcp_fallback_done) {
        info->dhcp_status = NET_DHCP_FAILED;
    } else if (s->dhcp_requested) {
        info->dhcp_status = dhcp_supplied_address(&s->netif)
            ? NET_DHCP_BOUND
            : NET_DHCP_PENDING;
    } else {
        info->dhcp_status = NET_DHCP_DISABLED;
    }
    return 0;
}

int net_get_info(struct net_info *info) {
    if (!info) {
        return NET_E_INVAL;
    }
    if (!net_initialized) {
        return NET_E_NOT_INIT;
    }
    int p = net_primary_iface();
    if (p < 0) {
        return NET_E_NOT_INIT;
    }
    return net_get_info_if(p, info);
}

int net_set_static_ip_if(int idx, uint32_t ip_addr, uint32_t netmask, uint32_t gateway) {
    struct net_if_slot *s = slot_at(idx);
    if (s == NULL) {
        return NET_E_INVAL;
    }
    if (!net_initialized || !s->attached) {
        return NET_E_NOT_INIT;
    }

    /* dhcp_stop + netif_set_addr from task context — core lock. */
    sys_prot_t lev = lwip_core_lock();
    if (s->dhcp_started) {
        dhcp_stop(&s->netif);
        s->dhcp_started = false;
    }
    s->dhcp_requested = false;
    s->dhcp_timeout_armed = false;
    s->dhcp_fallback_done = false;
    s->dhcp_retry_on_carrier = false;
    s->static_configured = ip_addr != 0;
    /* A configured static address is what a later DHCP timeout falls
     * back to (#1385). Before, the fallback stayed at the attach-time
     * placeholder: 10.0.2.15 for the first interface (so QEMU passed),
     * 0.0.0.0 for any other, so on jetson-nano-2 a DHCP timeout on usb0
     * after `ifconfig usb0 <addr>` dropped the address. Clearing the
     * address (0) keeps the last configured fallback. Re-attaching the
     * interface (`net restart`) resets it to the placeholder. */
    if (ip_addr != 0) {
        s->static_ip_fallback = ip_addr;
        s->static_nm_fallback = netmask;
        s->static_gw_fallback = gateway;
    }

    ip4_addr_t ip, nm, gw;
    ip.addr = ip_addr;
    nm.addr = netmask;
    gw.addr = gateway;
    netif_set_addr(&s->netif, &ip, &nm, &gw);
    net_update_default_route();
    lwip_core_unlock(lev);

    char ip_str[16];
    net_ip_to_str(ip_addr, ip_str);
    INFO("Static IP set on %s: %s", s->name, ip_str);
    return 0;
}

int net_set_static_ip(uint32_t ip_addr, uint32_t netmask, uint32_t gateway) {
    if (!net_initialized) {
        return NET_E_NOT_INIT;
    }
    return net_set_static_ip_if(net_primary_iface(), ip_addr, netmask, gateway);
}

int net_enable_dhcp_if(int idx) {
    struct net_if_slot *s = slot_at(idx);
    if (s == NULL) {
        return NET_E_INVAL;
    }
    if (!net_initialized || !s->attached) {
        return NET_E_NOT_INIT;
    }

    /* dhcp_* flags and dhcp_start race net_pump's link-state sync;
     * hold the core lock across the whole decision. */
    sys_prot_t lev = lwip_core_lock();
    s->dhcp_requested = true;
    s->dhcp_fallback_done = false;
    s->dhcp_retry_on_carrier = false;
    s->static_configured = false;

    if (s->dhcp_started) {
        lwip_core_unlock(lev);
        return NET_OK;
    }

    s->dhcp_timeout_armed = false;
    if (slot_link_is_up(s)) {
        int rc = net_start_dhcp_client(s, "manual request");
        lwip_core_unlock(lev);
        return rc;
    }

    lwip_core_unlock(lev);
    INFO("DHCP request on %s deferred until link-ready", s->name);
    return NET_OK;
}

int net_enable_dhcp(void) {
    if (!net_initialized) {
        return NET_E_NOT_INIT;
    }
    return net_enable_dhcp_if(net_primary_iface());
}

/*
 * `ifconfig <if> down|up` (#25): down releases the DHCP lease (or drops
 * the static address), takes the netif down and keeps it out of the
 * route choice, so the other interface carries all traffic (the bench
 * runs over the RJ45 only). Frames still drained from the driver are
 * discarded. Up brings the netif back and restarts DHCP.
 */
int net_iface_set_admin(int idx, bool up) {
    struct net_if_slot *s = slot_at(idx);
    if (s == NULL) {
        return NET_E_INVAL;
    }
    if (!net_initialized || !s->attached) {
        return NET_E_NOT_INIT;
    }
    sys_prot_t lev = lwip_core_lock();
    if (!up && !s->admin_down) {
        if (s->dhcp_started) {
            dhcp_release_and_stop(&s->netif);
        }
        s->dhcp_started = false;
        s->dhcp_requested = false;
        s->dhcp_timeout_armed = false;
        s->dhcp_fallback_done = false;
        s->dhcp_retry_on_carrier = false;
        s->static_configured = false;
        s->last_was_bound = false;
        netif_set_addr(&s->netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
        netif_set_down(&s->netif);
        s->admin_down = true;
        INFO("Network interface %s administratively down", s->name);
    } else if (up && s->admin_down) {
        s->admin_down = false;
        netif_set_up(&s->netif);
        INFO("Network interface %s administratively up", s->name);
    }
    net_update_default_route();
    lwip_core_unlock(lev);
    if (up) {
        return net_enable_dhcp_if(idx);
    }
    return 0;
}

bool net_iface_admin_up(int idx) {
    struct net_if_slot *s = slot_at(idx);
    return s != NULL && s->attached && !s->admin_down;
}

/*
 * One DHCP lease measurement (#25 bench, same definition as the Linux
 * reference's `dhclient -r` then `dhclient -1`): release the lease,
 * then time from dhcp_start() (the DISCOVER goes out at once) to the
 * bind seen by net_poll(). Task context only (sleeps); net_pump must be
 * running. Returns 0 and the time in *us_out, NET_E_TIMEOUT, or an
 * error.
 */
int net_dhcp_measure(int idx, uint32_t timeout_ms, struct net_dhcp_timing *out) {
    struct net_if_slot *s = slot_at(idx);
    if (s == NULL || out == NULL) {
        return NET_E_INVAL;
    }
    if (!net_initialized || !s->attached || s->admin_down) {
        return NET_E_NOT_INIT;
    }
    if (!slot_link_is_up(s)) {
        return NET_E_LINK_DOWN;
    }
    sys_prot_t lev = lwip_core_lock();
    if (s->dhcp_started) {
        dhcp_release_and_stop(&s->netif);
    }
    s->dhcp_started = false;
    s->dhcp_requested = false;
    s->last_was_bound = false;
    s->static_configured = false;
    lwip_core_unlock(lev);
    sleep_ms(500);   /* let the RELEASE go out before the new DISCOVER */

    lev = lwip_core_lock();
    uint32_t binds = s->dhcp_bind_count;
    s->dhcp_fallback_done = false;
    s->dhcp_retry_on_carrier = false;
    s->dhcp_requested = true;
    memset(&s->dtr, 0, sizeof(s->dtr));
    s->dtr_armed = true;
    s->dtr.start_us = net_now_us();
    int rc = net_start_dhcp_client(s, "lease measurement");
    lwip_core_unlock(lev);
    if (rc != NET_OK) {
        s->dtr_armed = false;
        return rc;
    }
    uint32_t start = sys_now();
    rc = NET_E_TIMEOUT;
    while (sys_now() - start < timeout_ms) {
        if (__atomic_load_n(&s->dhcp_bind_count, __ATOMIC_ACQUIRE) != binds) {
            rc = 0;
            break;
        }
        net_poll();   /* as the shell ping loop does; also works without net_pump */
    }
    lev = lwip_core_lock();
    s->dtr_armed = false;
    s->dtr.bound_us = rc == 0 ? s->bound_us : 0;
    *out = s->dtr;
    lwip_core_unlock(lev);
    return rc;
}

int net_ping(uint32_t addr, uint16_t seq, ping_callback_t callback, void *user) {
    if (!net_initialized) {
        return NET_E_NOT_INIT;
    }

    /* pbuf_alloc / raw_sendto and the ping_state handoff to the
     * net_pump-side ping_recv callback — core lock. The pending check
     * is inside it too, so the check and the set below are atomic. */
    sys_prot_t lev = lwip_core_lock();

    if (ping_state.pending || ping_pcb == NULL) {
        lwip_core_unlock(lev);
        return NET_E_BUSY;  /* Previous ping still pending */
    }

    /* Create ICMP echo request */
    struct pbuf *p = pbuf_alloc(PBUF_IP, 8 + 32, PBUF_RAM);
    if (!p) {
        lwip_core_unlock(lev);
        return NET_E_NO_MEM;
    }

    uint8_t *icmp = (uint8_t *)p->payload;
    icmp[0] = 8;        /* Type: Echo Request */
    icmp[1] = 0;        /* Code: 0 */
    icmp[2] = 0;        /* Checksum (calculated below) */
    icmp[3] = 0;
    icmp[4] = 0;        /* Identifier high */
    icmp[5] = 1;        /* Identifier low */
    icmp[6] = seq >> 8; /* Sequence high */
    icmp[7] = seq & 0xFF; /* Sequence low */

    for (int i = 0; i < 32; i++) {
        icmp[8 + i] = i;
    }

    uint32_t sum = 0;
    for (int i = 0; i < 40; i += 2) {
        sum += (icmp[i] << 8) | icmp[i + 1];
    }
    sum = (sum >> 16) + (sum & 0xFFFF);
    sum += (sum >> 16);
    uint16_t checksum = ~sum;
    icmp[2] = checksum >> 8;
    icmp[3] = checksum & 0xFF;

    ping_state.callback = callback;
    ping_state.user = user;
    ping_state.seq = seq;
    ping_state.addr = addr;
    ping_state.send_time = sys_now();
    ping_state.pending = true;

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

void net_get_stats_if(int idx, struct net_stats *stats) {
    if (stats == NULL) {
        return;
    }
    struct net_if_slot *s = slot_at(idx);
    if (s == NULL) {
        memset(stats, 0, sizeof(*stats));
        return;
    }
    *stats = s->stats;
}

void net_stats_rx_no_buffers_inc(void) {
    net_statistics.rx_no_buffers++;
}

char *net_ip_to_str(uint32_t addr, char *buf) {
    uint8_t *b = (uint8_t *)&addr;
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

/* Initialized and at least one interface has carrier. */
bool net_is_up(void) {
    return net_initialized && any_link_up();
}
