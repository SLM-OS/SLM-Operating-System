/**
 * Network Subsystem API for SLM-OS
 *
 * High-level network interface that abstracts the lwIP stack and
 * VirtIO-Net driver. Provides simple packet send/receive and
 * configuration functions.
 */

#ifndef NET_H
#define NET_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "slm_chksum.h"   /* slm_chksum / slm_memcpy and their switches */

/* -------------------------------------------------------------------------- */
/* Error codes                                                                 */
/* -------------------------------------------------------------------------- */

/*
 * Networking-specific error codes (#213).
 *
 * Public net_* functions return negative values from this enum on
 * failure, 0 on success. Source-compat with the old "return -1 on
 * any error" contract: every enum value is <=0, so existing
 * `if (rc < 0)` checks keep working — they just see a more specific
 * code when they care.
 *
 * NET_E_GENERIC (-1) is retained for sites where the failure mode
 * isn't worth enumerating (e.g. forwarded from a third-party
 * library). Prefer a specific code whenever possible.
 *
 * Naming aligned loosely with Linux errno where there's a match.
 * Freestanding C — no <errno.h> — so the SLM-OS codes are defined locally.
 */
enum net_error {
    NET_OK            = 0,
    NET_E_GENERIC     = -1,   /* catch-all, for compatibility */
    NET_E_NOT_INIT    = -2,   /* networking subsystem not initialized */
    NET_E_NO_DRIVER   = -3,   /* no net_driver registered */
    NET_E_NO_DEVICE   = -4,   /* driver could not find hardware */
    NET_E_NO_MEM      = -5,   /* pbuf / pmm / pool allocation failed */
    NET_E_BUSY        = -6,   /* operation in progress (ping pending, queue full) */
    NET_E_TIMEOUT     = -7,   /* TX completion, DHCP bind, ARP resolve */
    NET_E_INVAL       = -8,   /* bad argument (NULL, out of range) */
    NET_E_TOO_LARGE   = -9,   /* packet exceeds MTU */
    NET_E_LINK_DOWN   = -10,  /* physical link is down */
    NET_E_PROTO       = -11,  /* feature negotiation / version mismatch */
};

/**
 * Convert a net_error code to a short human-readable string.
 *
 * Returns a pointer to a static string; never NULL. Handles both
 * the enum values (e.g. -7) and raw negative values that don't
 * match any enum member (returned as "unknown").
 */
const char *net_strerror(int err);

/* -------------------------------------------------------------------------- */
/* Network Subsystem Initialization                                            */
/* -------------------------------------------------------------------------- */

/**
 * Initialize the network subsystem
 *
 * This function:
 * 1. Initializes the VirtIO-Net driver
 * 2. Initializes the lwIP TCP/IP stack
 * 3. Configures the network interface
 * 4. Starts DHCP if enabled
 *
 * @return  0 on success, negative error code on failure: NET_E_NO_DRIVER
 *          with no driver registered, NET_E_LINK_DOWN when every driver
 *          that failed reported no link at init (a NIC with no carrier),
 *          NET_E_GENERIC for any other failure (#1347)
 */
int net_init(void);

/**
 * The net_init failure code for the init() return codes of the drivers
 * that failed (#1347): NET_E_LINK_DOWN when n > 0 and every code is
 * NET_E_LINK_DOWN, else NET_E_GENERIC.
 */
int net_init_failure_code(const int *rcs, int n);

/**
 * True once the lwIP stack itself is initialized (inside the first
 * net_init, before any driver attaches). The loopback interface
 * (127.0.0.1) exists from then on, even when net_init failed because
 * no NIC attached.
 */
bool net_stack_initialized(void);

/**
 * Initialize the lwIP stack if this boot has not done so yet (no
 * interface is attached). net_init calls it; so does test code that
 * needs an lwIP buffer before the network is brought up.
 *
 * @return true when this call ran the initialization
 */
bool net_stack_init_once(void);

/**
 * Tear down the network subsystem so it can be re-initialized
 * without a reboot. Use case: TCP/lwIP wedge recovery — pbuf pool
 * stuck, RX-stall watchdog ALARMED, telnet sessions unresponsive.
 *
 * Releases the DHCP lease, aborts every TCP PCB, removes the netif,
 * and resets the RX-stall watchdog state. The lwIP subsystem itself
 * (memory pools, timer wheel) is NOT re-initialized — `lwip_init()`
 * is documented as one-shot per process.
 *
 * After this, `net_is_up()` returns false. Subsequent `net_init()`
 * brings the netif back up and restarts DHCP.
 *
 * Listening services (telnetd, telemetryd, iperf3d, sshd, bulk) close
 * their own listen pcbs here; the next successful `net_init()` restarts
 * each one that was listening, on the same port (bulk excepted: its
 * listener is armed per transfer). Listen pcbs with no owner row are
 * left open, never freed (#1415).
 *
 * Idempotent — calling on an uninitialized stack is a no-op.
 *
 * Caveat: aborts every TCP PCB including the caller's own session
 * if invoked from a TCP shell. Initiate from serial console for
 * safe wedge recovery.
 *
 * @return  0 on success.
 */
int net_shutdown(void);

/* Listen-pcb owner table (#1415), for tests and diagnostics. */
int         net_listen_service_count(void);
const char *net_listen_service_name(int i);
/* Listen pcbs the last net_shutdown found with no owner row. */
uint32_t    net_shutdown_unowned_listeners(void);

/**
 * Process pending network events
 *
 * This function must be called periodically (e.g., from main loop or
 * a dedicated network task) to:
 * - Process received packets
 * - Handle lwIP timers
 * - Service TCP/UDP connections
 *
 * In a single-threaded (NO_SYS) lwIP configuration, this is the
 * main entry point for network processing.
 */
void net_poll(void);

/*
 * Background task entry that loops net_poll() + task_sleep_ms(10). Spawned
 * once at boot (from main.c) so the RX path keeps draining when no
 * foreground command is explicitly polling — otherwise SLM-OS only
 * responds to inbound traffic while the shell is inside `ping` or
 * net_init's DHCP wait.
 */
void net_pump_task_entry(void *arg);

/* net_pump cadence (see lwip_slm.c): POLL spins while traffic flows,
 * WAKE sleeps between interrupts. */
#define NET_PUMP_POLL 0
#define NET_PUMP_WAKE 1
void net_pump_set_mode(int mode);
int  net_pump_get_mode(void);
void net_pump_get_counts(uint64_t *yields, uint64_t *sleeps);

/*
 * Grace window for interrupt-less drivers (NET_DRV_F_POLLED, usb0;
 * #1318): after rx/tx activity on such an interface, net_pump yields
 * instead of sleeping until `ms` milliseconds have passed with none.
 * 0 restores the old behaviour (sleep at the first empty pass).
 */
#define NET_PUMP_GRACE_MS_DEFAULT 2u
void     net_pump_set_grace_ms(uint32_t ms);
uint32_t net_pump_get_grace_ms(void);
uint64_t net_pump_get_grace_yields(void);
/* Pure decision helper (host-testable): true when the pump should yield
 * rather than sleep after an empty pass. sys_now() wrap-safe. */
bool net_pump_in_grace(uint32_t now_ms, uint32_t last_polled_activity_ms,
                       bool polled_seen, uint32_t grace_ms);
/* Called from net_poll hooks that need the next poll at once (a paced
 * sender with nothing to receive). */
void net_request_fast_poll(void);

/* RX path: direct (driver copies into the lwIP pbuf) or copy (static
 * buffer, then pbuf_take). See lwip_slm.c. */
void net_rx_set_direct(bool direct);
bool net_rx_get_direct(void);

/* -------------------------------------------------------------------------- */
/* Network Interface Configuration                                             */
/* -------------------------------------------------------------------------- */

/**
 * DHCP client state.
 *
 * NET_DHCP_DISABLED: DHCP not running (static IP in use)
 * NET_DHCP_PENDING:  DHCP started, no lease yet
 * NET_DHCP_BOUND:    DHCP bound an address; ip_addr is from DHCP server
 * NET_DHCP_FAILED:   DHCP timed out or failed; fell back to static IP
 */
enum net_dhcp_status {
    NET_DHCP_DISABLED = 0,
    NET_DHCP_PENDING  = 1,
    NET_DHCP_BOUND    = 2,
    NET_DHCP_FAILED   = 3,
};

/**
 * Network interface information
 */
struct net_info {
    uint8_t  mac[6];        /* MAC address */
    uint32_t ip_addr;       /* IPv4 address (network byte order) */
    uint32_t netmask;       /* Subnet mask (network byte order) */
    uint32_t gateway;       /* Default gateway (network byte order) */
    bool     link_up;       /* Physical link status */
    bool     dhcp_enabled;  /* DHCP in use (any active state) */
    enum net_dhcp_status dhcp_status;  /* Detailed DHCP state */
};

/**
 * Get current network interface information
 *
 * @param info  Pointer to structure to fill
 * @return  0 on success, negative on error
 */
int net_get_info(struct net_info *info);

/**
 * Set static IP configuration
 *
 * Disables DHCP and sets a static IP address.
 *
 * @param ip_addr   IPv4 address (network byte order)
 * @param netmask   Subnet mask (network byte order)
 * @param gateway   Default gateway (network byte order)
 * @return  0 on success, negative on error
 */
int net_set_static_ip(uint32_t ip_addr, uint32_t netmask, uint32_t gateway);

/**
 * Enable DHCP client
 *
 * @return  0 on success, negative on error
 */
int net_enable_dhcp(void);

/**
 * Override the DHCP bind timeout at runtime.
 *
 * Primarily for tests that want to exercise the auto-DHCP fallback
 * path without waiting the full default (10 s). 0 is taken as is: the
 * next check falls back at once (tests use it for that). Restore the
 * value net_get_dhcp_timeout_ms() returned before.
 *
 * @param ms  New timeout in milliseconds
 */
void net_set_dhcp_timeout_ms(uint32_t ms);

/**
 * Query the current DHCP bind timeout.
 *
 * @return  Timeout in milliseconds
 */
uint32_t net_get_dhcp_timeout_ms(void);

/**
 * Check whether DHCP has exceeded its bind timeout, and fall back to
 * the static IP configuration if so. net_poll() calls this once per
 * poll; tests can call it directly to deterministically trigger
 * fallback without racing the packet receive path.
 *
 * @return  1 if fallback fired, 0 if no action was taken
 */
int net_dhcp_check_timeout(void);

/**
 * Number of distinct DHCP-bound transitions since boot.
 *
 * Increments each time the netif transitions from not-bound to bound
 * (covers fresh DHCP acquisition and rebind after release/renew).
 * Used by tests (issue #201) to verify the status callback fired;
 * also useful for diagnostics.
 *
 * @return  Monotonic count of BOUND transitions
 */
uint32_t net_get_dhcp_bind_count(void);

/**
 * Carrier-change counters since boot (#25). See the link contract in
 * net_driver.h. All counts are monotonic.
 */
struct net_link_stats {
    uint32_t driver_events;      /* net_driver_link_event() calls */
    uint32_t up_transitions;     /* netif link up, replays included */
    uint32_t down_transitions;   /* netif link down, replays included */
    uint32_t bounces_replayed;   /* down+up pairs seen only as events */
    uint32_t dhcp_carrier_restarts;  /* DHCP restarted after fallback */
    uint32_t last_change_ms;     /* sys_now() of the last transition, 0 if none */
};

/**
 * Copy the carrier-change counters.
 *
 * @param out  Filled on success
 * @return  0, or NET_E_INVAL for NULL
 */
int net_get_link_stats(struct net_link_stats *out);

/* -------------------------------------------------------------------------- */
/* Several interfaces (#25)                                                    */
/* -------------------------------------------------------------------------- */

/*
 * Interface index = enum net_if_class (net_driver.h): 0 = "eth0" (the
 * board's wired NIC), 1 = "usb0" (USB CDC-ECM). The calls above without
 * an index act on the primary interface: the default-route netif when
 * one is attached, else eth0, else usb0.
 *
 * Default route: eth0 when its link is up and it holds a DHCP lease or
 * a static address set with net_set_static_ip_if(); otherwise usb0
 * under the same test; otherwise the first netif with link up and any
 * address (a DHCP-timeout fallback counts here); otherwise eth0 if
 * attached. Re-evaluated on every net_poll(); every change prints one
 * "net: default route" line.
 */
#define NET_MAX_IFACES 2

/** Name of interface idx ("eth0", "usb0"), or NULL if out of range. */
const char *net_iface_name(int idx);

/** Index of an interface name, or -1. */
int net_iface_lookup(const char *name);

/** True while interface idx has a netif in lwIP. */
bool net_iface_attached(int idx);

/** Index of the default-route interface, or -1 if none is attached. */
int net_default_iface(void);

/** Index the no-index calls act on, or -1 if no driver is registered. */
int net_primary_iface(void);

/* Per-interface forms of the calls above. NET_E_INVAL for a bad index,
 * NET_E_NOT_INIT when that interface is not attached. */
int net_get_info_if(int idx, struct net_info *info);
/* The address a DHCP timeout on interface `idx` falls back to: the last
 * non-zero net_set_static_ip_if() address, else the attach-time
 * placeholder (10.0.2.15 for the first interface, 0.0.0.0 otherwise). */
int net_get_static_fallback_if(int idx, uint32_t *ip_addr);
int net_set_static_ip_if(int idx, uint32_t ip_addr, uint32_t netmask,
                         uint32_t gateway);
int net_enable_dhcp_if(int idx);
int net_get_link_stats_if(int idx, struct net_link_stats *out);
uint32_t net_get_dhcp_bind_count_if(int idx);
/* Microseconds since boot of the last DHCP bind on idx; 0 if none. */
uint64_t net_get_dhcp_bound_us_if(int idx);

/*
 * Carrier-change log (#25). One entry per carrier change the net layer
 * applies to a netif (a replayed between-polls bounce gives a down and an
 * up entry with `replayed` set). Each entry is also printed once on the
 * console, from net_poll() after the lwIP core lock is released, as
 *   [  123.456789] eth0: link down
 * on the monotonic boot clock (microseconds since boot). The time is when
 * net_poll applied the change, at most one poll (~10 ms with net_pump)
 * after the carrier changed.
 */
#define NET_LINKLOG_LEN 64
#define NET_LINKLOG_FMT "[%5u.%06u] %s: link %s"
#define NET_LINKLOG_ARGS(e) \
    (unsigned)((e)->us / 1000000u), (unsigned)((e)->us % 1000000u), \
    net_iface_name((e)->iface), (e)->up ? "up" : "down"

struct net_link_event {
    uint64_t us;        /* microseconds since boot */
    uint32_t seq;       /* 1-based, monotonic since boot */
    uint8_t  iface;     /* NET_IF_* */
    bool     up;
    bool     replayed;  /* half of a bounce seen only as a driver event */
};

/* Copy the newest min(max, logged) entries, oldest first; returns the
 * count. The ring keeps the last NET_LINKLOG_LEN entries. */
int net_linklog_read(struct net_link_event *out, int max);
/* Total entries logged since boot (also the seq of the newest). */
uint32_t net_linklog_count(void);

/* `ifconfig <if> down|up`: down releases the lease, takes the netif
 * down and out of the route choice; up restarts DHCP. */
int net_iface_set_admin(int idx, bool up);
bool net_iface_admin_up(int idx);

/*
 * Release the lease on idx and time a fresh DHCP exchange. Task
 * context (polls the stack itself). Times are microseconds since boot; a phase not
 * seen is 0. DISCOVER/REQUEST are taken when the frame is handed to the
 * driver, OFFER/ACK when the driver hands the frame to the net layer
 * (on-the-wire order, the same points a capture on the DUT would see).
 */
struct net_dhcp_timing {
    uint64_t start_us;      /* dhcp_start() */
    uint64_t discover_us;   /* first DISCOVER sent */
    uint64_t offer_us;      /* first OFFER received */
    uint64_t request_us;    /* first REQUEST sent */
    uint64_t ack_us;        /* first ACK received */
    uint64_t bound_us;      /* bind seen by net_poll */
};
int net_dhcp_measure(int idx, uint32_t timeout_ms, struct net_dhcp_timing *out);

/* DHCP message type (option 53: 1 DISCOVER, 2 OFFER, 3 REQUEST, 5 ACK,
 * 6 NAK, ...) of an Ethernet/IPv4/UDP 67<->68 frame, or 0. */
int net_dhcp_frame_type(const uint8_t *frame, size_t len);

/**
 * Per-interface packet counters (net_get_stats() is the sum over all
 * interfaces). Zeroed for a bad index.
 */
struct net_stats;
void net_get_stats_if(int idx, struct net_stats *stats);

/*
 * Application hooks run by net_poll() under the lwIP core lock, after
 * the RX drain and timers: iperf3 server and bulk transfer (#25) keep
 * their senders fed from here. Each must be cheap when idle.
 */
void iperf3d_poll(void);
void bulk_xfer_poll(void);

/* -------------------------------------------------------------------------- */
/* ICMP (Ping) Support                                                         */
/* -------------------------------------------------------------------------- */

/**
 * Ping result callback
 *
 * @param seq       Sequence number
 * @param addr      Target IP address (network byte order)
 * @param rtt_ms    Round-trip time in milliseconds
 * @param success   true if reply received, false if timeout
 * @param user      User-provided context pointer
 */
typedef void (*ping_callback_t)(uint16_t seq, uint32_t addr, uint32_t rtt_ms,
                                bool success, void *user);

/**
 * Send an ICMP echo request (ping)
 *
 * @param addr      Target IP address (network byte order)
 * @param seq       Sequence number
 * @param callback  Callback for result (may be NULL for fire-and-forget)
 * @param user      User context passed to callback
 * @return  0 if request sent, negative on error
 */
int net_ping(uint32_t addr, uint16_t seq, ping_callback_t callback, void *user);

/* -------------------------------------------------------------------------- */
/* Network Statistics                                                          */
/* -------------------------------------------------------------------------- */

/**
 * Network statistics
 */
struct net_stats {
    uint64_t rx_packets;    /* Packets received */
    uint64_t tx_packets;    /* Packets transmitted */
    uint64_t rx_bytes;      /* Bytes received */
    uint64_t tx_bytes;      /* Bytes transmitted */
    uint64_t rx_errors;     /* Receive errors */
    uint64_t tx_errors;     /* Transmit errors */
    uint64_t rx_dropped;    /* Packets dropped at lwIP layer (pbuf alloc fail, input reject) */
    uint64_t rx_no_buffers; /* Packets dropped by driver: RX virtqueue post failed (no descriptor) */
    uint64_t tx_busy;       /* Sends refused because the driver TX ring was full (retried) */
    uint64_t tx_no_carrier; /* Sends dropped because the driver reported no carrier */
};

/**
 * Get network statistics
 *
 * @param stats  Pointer to structure to fill
 */
void net_get_stats(struct net_stats *stats);

/**
 * Bump the rx_no_buffers counter from a driver.
 *
 * Called by NIC drivers when they fail to post an RX descriptor —
 * typically during re-post after recv, if the virtqueue descriptor
 * pool is exhausted under sustained burst traffic. Makes the
 * underlying silent drop visible in `netstat`.
 */
void net_stats_rx_no_buffers_inc(void);

/* -------------------------------------------------------------------------- */
/* RX-stall watchdog                                                           */
/* -------------------------------------------------------------------------- */

/**
 * Snapshot of the RX-stall watchdog state.
 *
 * Captured by `net_watchdog_get` and dumped automatically (one-shot)
 * when the watchdog detects link-up but no RX for `stall_threshold_ms`.
 * Exposes enough state to diagnose the four most common stall causes
 * without needing to reach for serial: pbuf-pool exhaustion, TCP-PCB
 * exhaustion, lwIP heap exhaustion, and "no RX coming in at all"
 * (driver / link-layer wedge).
 */
struct net_watchdog_snapshot {
    bool      armed;                /* watchdog enabled (link-up + RX seen at least once) */
    bool      alarmed;               /* currently in stalled state */
    uint32_t  ms_since_last_rx;      /* monotonic ms since last successful pbuf_alloc */
    uint32_t  stall_threshold_ms;    /* config threshold */
    uint64_t  rx_packets;            /* mirror of net_stats.rx_packets at sample time */
    uint64_t  rx_dropped;            /* lwIP-layer drops */
    uint64_t  rx_no_buffers;         /* driver-layer drops */
    uint16_t  pbuf_pool_used;        /* lwip_stats.memp[MEMP_PBUF_POOL]->used */
    uint16_t  pbuf_pool_avail;       /* configured PBUF_POOL_SIZE */
    uint16_t  pbuf_pool_peak;        /* lwip_stats.memp[MEMP_PBUF_POOL]->max — high-water mark */
    uint32_t  pbuf_pool_err;         /* lwip_stats.memp[MEMP_PBUF_POOL]->err — alloc-failure count */
    uint16_t  tcp_pcb_used;
    uint16_t  tcp_pcb_avail;
    uint32_t  heap_used;             /* lwip_stats.mem.used */
    uint32_t  heap_used_peak;        /* lwip_stats.mem.max — high-water mark since boot */
    uint32_t  heap_avail;            /* lwip_stats.mem.avail */
    uint32_t  stall_events;          /* count of stall→alarm transitions since boot */
    uint32_t  recovery_events;       /* count of alarm→recovery transitions since boot */
};

/**
 * Sample the watchdog state.
 *
 * Cheap (a handful of static loads). Safe to call from any task or
 * from the M3 telemetry feed publisher.
 */
void net_watchdog_get(struct net_watchdog_snapshot *out);

/**
 * Override the stall threshold at runtime.
 *
 * Default is `NET_RX_STALL_THRESHOLD_MS` (10 s). Tests pass a smaller
 * value (e.g. 200 ms) to drive the alarm path without sleeping the
 * whole CI run; pass 0 to restore the default. Negative / wrap values
 * are clamped to a minimum of 100 ms so a unit test cannot
 * accidentally turn the watchdog into a busy log spammer.
 */
void net_watchdog_set_threshold_ms(uint32_t ms);

/* -------------------------------------------------------------------------- */
/* Utility Functions                                                           */
/* -------------------------------------------------------------------------- */

/**
 * Convert IPv4 address to string
 *
 * @param addr      IPv4 address (network byte order)
 * @param buf       Buffer for string (at least 16 bytes)
 * @return  Pointer to buf
 */
char *net_ip_to_str(uint32_t addr, char *buf);

/**
 * Convert string to IPv4 address
 *
 * @param str       IP address string (e.g., "10.0.2.15")
 * @param addr      Output: IPv4 address (network byte order)
 * @return  0 on success, negative on parse error
 */
int net_str_to_ip(const char *str, uint32_t *addr);

/**
 * Create IPv4 address from octets
 *
 * @param a, b, c, d  Address octets (a.b.c.d)
 * @return  IPv4 address in network byte order
 */
static inline uint32_t net_ip4_addr(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return ((uint32_t)a) | ((uint32_t)b << 8) |
           ((uint32_t)c << 16) | ((uint32_t)d << 24);
}

/**
 * Check if network is initialized
 *
 * @return  true if network subsystem is ready
 */
bool net_is_up(void);

/* -------------------------------------------------------------------------- */
/* Shell Command Registration                                                  */
/* -------------------------------------------------------------------------- */

/**
 * Register network shell commands
 *
 * Registers ping, ifconfig, and netstat commands with the shell.
 * Called automatically by shell_init() on QEMU platform.
 */
void net_shell_init(void);

/* -------------------------------------------------------------------------- */
/* lwIP RNG                                                                    */
/* -------------------------------------------------------------------------- */

/**
 * Generate a 32-bit pseudo-random number.
 *
 * Mixes the platform timer count into a Numerical-Recipes LCG state on
 * every call. Used by lwIP for TCP ISN and ephemeral-port selection;
 * also a convenient cheap RNG elsewhere in the kernel. NOT
 * cryptographically secure.
 *
 * Defined in `kernel/net/sys_arch.c`. Also declared in
 * `kernel/include/arch/cc.h` (the lwIP-side header) since lwIP wires
 * `LWIP_RAND()` to it directly.
 */
uint32_t lwip_rand_slm(void);

/**
 * Mix `len` bytes of additional entropy into the lwIP RNG state.
 *
 * Called once at boot from kernel_main with firmware-supplied
 * /chosen/{rng-seed,kaslr-seed} values from the DTB. Replaces the
 * hardcoded LCG starting state with per-boot entropy so TCP ISN and
 * ephemeral-port choices vary across reboots. Underlying RNG is still
 * non-cryptographic (LCG + timer mix) — this just removes the
 * constant-seed leak.
 *
 * Safe to call with interrupts disabled. NOT safe to call concurrently
 * with `lwip_rand_slm`.
 */
void lwip_rand_seed(const void *bytes, uint32_t len);

#endif /* NET_H */
