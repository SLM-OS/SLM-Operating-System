/**
 * Network Driver Abstraction for SLM-OS
 *
 * Lightweight driver ops struct that decouples the lwIP netif adapter
 * (lwip_slm.c) from any specific hardware driver. Each platform
 * registers its driver via net_register_driver() before net_init().
 *
 * Several interfaces (#25)
 * ------------------------
 * One driver per interface class can be registered at a time, and each
 * registered driver gets its own lwIP netif:
 *
 *   NET_IF_ETH -> "eth0": the board's wired NIC (Jetson RJ45 RTL8168,
 *                 Pi 5 MACB, QEMU/x86 virtio-net). The default (0), so
 *                 a driver that leaves .iface unset is an Ethernet NIC.
 *   NET_IF_USB -> "usb0": a USB CDC-ECM adapter.
 *
 * A driver registered after net_init() (CDC-ECM after a late USB
 * enumeration) is initialised and attached by the next net_poll(),
 * outside the lwIP core lock. A netif never changes to a driver of
 * another class: the RJ45 and a USB adapter each keep their own netif,
 * so a late CDC-ECM registration cannot take over eth0 (this replaces
 * the single-slot "first registration wins" stopgap). Registering a
 * different driver of the SAME class replaces the ops of that class's
 * netif in place; only tests do that (a wrapper around the live eth0
 * driver), and production has one driver per class.
 *
 * The ops take no context argument: the net layer always knows which
 * netif it is serving and calls that netif's driver.
 */

#ifndef NET_DRIVER_H
#define NET_DRIVER_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/*
 * Link (carrier) contract (#25)
 * -----------------------------
 * init()
 *     Must not wait for carrier or for autonegotiation. Return 0 once
 *     the device can send and receive (rings up, PHY started); a
 *     cable-absent boot then gets a working netif with the link down,
 *     and boot and the shell carry on. Return <0 only when the device
 *     cannot be used at all.
 *
 * link_status()
 *     Returns the driver's latest carrier view. Called from net_poll()
 *     on every poll with the lwIP core lock held (IRQs off on CPU 0),
 *     so it must be cheap and non-blocking, take no sleeping lock, print
 *     nothing, and touch no MMIO of a block that may be unpowered. A
 *     cached value refreshed by the driver's IRQ handler or its own
 *     status poll is the expected implementation.
 *
 * net_driver_link_event(up)
 *     Optional. A driver that sees carrier changes (link-change IRQ, PHY
 *     status poll) calls it once per change it observes, from any
 *     context including an IRQ handler, AFTER updating the value
 *     link_status() returns. It only updates atomics: no lock, no
 *     allocation, no UART. net_poll() handles the level from
 *     link_status() as before; the event adds one thing: when carrier
 *     went down and came back between two polls (the level reads "up"
 *     both times), net_poll() replays the down + up pair to lwIP, so a
 *     bound DHCP lease is re-confirmed (lwIP sends a REBOOT REQUEST on
 *     link up) and a mid-discovery DHCP restarts with a fresh budget.
 *     Drivers that never call it still get every change that lasts
 *     longer than one poll (~10 ms with net_pump running).
 *
 * What the net layer does on carrier changes (kernel/net/lwip_slm.c):
 *     down: netif link down; DHCP still discovering is paused (its
 *           fallback timer stops); a bound lease is kept.
 *     up:   netif link up; a bound lease is re-confirmed; paused or
 *           deferred DHCP starts with a fresh budget; if DHCP had timed
 *           out to the static fallback address, DHCP is restarted
 *           (cleared by net_set_static_ip()).
 *     No carrier at boot: auto-DHCP is deferred until the first link
 *     up and never blocks; nothing waits for a lease.
 *     Counters: net_get_link_stats() (net.h).
 */
void net_driver_link_event(bool up);

/*
 * Per-driver variant: latches the event on the netif `drv` serves.
 * Drivers should prefer it; net_driver_link_event(up) is kept for
 * single-NIC drivers and applies to the NET_IF_ETH netif.
 */
struct net_driver;
void net_driver_link_event_from(const struct net_driver *drv, bool up);

/*
 * RX wake hook (#25). net_pump sleeps 10 ms when a poll found nothing;
 * a driver with an RX (or TX-completion) interrupt calls this from its
 * IRQ handler so the next net_poll() runs at once instead of up to
 * 10 ms later. IRQ-safe, any CPU: it only bumps a counter and wakes the
 * pump task (task_sleep_wake, irqsave lock; a wake that lands before
 * the pump sleeps makes that sleep return at once). No UART, no lwIP.
 * A driver that masks its interrupt until net_poll() drains RX unmasks
 * it from recv()/tx_reap() when its ring is empty.
 */
void net_driver_rx_wake(void);
uint32_t net_get_rx_wake_count(void);

/* Interface classes; the value is also the netif slot index. */
enum net_if_class {
    NET_IF_ETH   = 0,   /* "eth0" */
    NET_IF_USB   = 1,   /* "usb0" */
    NET_IF_COUNT = 2,
};

/*
 * Offload features (net_driver.features). A driver sets a bit only if
 * the hardware does the work for every frame on that netif; lwip_slm.c
 * then stops lwIP from generating (TX) or verifying (RX) that checksum
 * on that netif. With TX offload lwIP leaves the IP header checksum
 * and/or the TCP/UDP checksum field zero, and the driver must have the
 * hardware fill it for every frame it sends: parse the frame it is
 * given (ethertype 0x0800, IP protocol 6/17, IHL) and set the
 * descriptor's checksum-request bits (RTL8168: opts2 IPCS/TCPCS/UDPCS
 * plus the L4 offset as Linux r8169 does). Frames that are not IPv4
 * TCP/UDP need no bits. With RX offload the driver must drop (and
 * count) frames whose descriptor reports a bad IP/TCP/UDP checksum,
 * and pass the rest; a frame the hardware did not check (non-IPv4,
 * fragment) must still be passed, and lwIP will not verify it either,
 * so only set the RX bits if the hardware checks every TCP/UDP frame
 * it accepts. Read once when the netif attaches.
 */
#define NET_DRV_F_TX_CSUM_IP    (1u << 0)
#define NET_DRV_F_TX_CSUM_TCP   (1u << 1)
#define NET_DRV_F_TX_CSUM_UDP   (1u << 2)
#define NET_DRV_F_RX_CSUM_IP    (1u << 3)
#define NET_DRV_F_RX_CSUM_TCP   (1u << 4)
#define NET_DRV_F_RX_CSUM_UDP   (1u << 5)

/*
 * The driver has no RX/TX interrupt and never calls net_driver_rx_wake():
 * frames and completions are seen only when net_poll() runs (usb0, whose
 * xHCI event ring is polled). net_pump then keeps polling for a short
 * grace window after the interface's last activity instead of sleeping
 * its 10 ms backstop at the first empty pass (#1318).
 */
#define NET_DRV_F_POLLED        (1u << 6)

/*
 * Scatter-gather TX (#25). lwIP hands a frame to the netif as a pbuf
 * chain (Ethernet/IP/TCP headers in one pbuf, payload in others when
 * tcp_write ran without a copy). A driver with send_sg gets the chain
 * as up to NET_TX_MAX_SEGS segments instead of one flattened copy.
 * Longer chains, or drivers without send_sg, still go through send().
 */
#define NET_TX_MAX_SEGS 8
struct net_tx_seg {
    const void *data;
    uint16_t    len;
};
/* send_sg return value: the driver DMAs straight from the segments and
 * keeps them until TX completion; it must then call
 * net_driver_tx_release(token) exactly once per NET_TX_HELD, in net_poll
 * context with the lwIP core lock held: from tx_reap(), or from send() /
 * send_sg() when they reclaim completed descriptors on a full ring. */
#define NET_TX_HELD 1
void net_driver_tx_release(void *token);

struct net_driver {
    const char *name;
    int  (*init)(void);
    /*
     * send() submits a packet for transmission and returns
     * immediately. Return values:
     *   0           — submitted; the buffer has been copied and the
     *                 caller may free it. Completion happens
     *                 asynchronously via tx_reap().
     *   NET_E_BUSY  — TX pool exhausted; caller should retry after
     *                 net_poll() drains some completions.
     *   <0          — other error per net_error.
     */
    int  (*send)(const void *buf, size_t len);
    int  (*recv)(void *buf, size_t max_len);
    void (*get_mac)(uint8_t mac[6]);
    bool (*link_status)(void);
    /*
     * Drain completed TX descriptors and free their pool buffers.
     * Called from net_poll() once per poll. Optional — drivers that
     * complete TX synchronously inside send() may leave it NULL.
     */
    void (*tx_reap)(void);
    /* Interface class (enum net_if_class); 0 = NET_IF_ETH. */
    uint8_t  iface;
    /* NET_DRV_F_* offload bits; 0 = lwIP does every checksum. */
    uint32_t features;
    /*
     * Frames send() accepts back to back, with nothing reaped, before it
     * returns NET_E_BUSY: the TX buffer pool or ring size. Tests ask for
     * it instead of assuming virtio-net's 16 (#1388); 0 = not stated.
     */
    uint32_t tx_depth;
    /*
     * Optional scatter-gather send of one frame of `total` bytes in
     * `nseg` segments (1..NET_TX_MAX_SEGS), called under the lwIP core
     * lock like send(). Returns 0 if the driver copied the bytes (the
     * segments may be reused at once), NET_TX_HELD if it keeps
     * referencing them until net_driver_tx_release(token), NET_E_BUSY
     * when the ring is full (nothing kept; lwIP retries), or another
     * negative NET_E_* code.
     */
    int (*send_sg)(const struct net_tx_seg *segs, unsigned nseg, size_t total,
                   void *token);
};

/**
 * Register a network driver into the slot of its class (drv->iface).
 *
 * Before net_init(): net_init() attaches it. After net_init(): the
 * next net_poll() initialises and attaches it (hot plug). Replacing
 * the driver of an attached class swaps the ops of the live netif.
 *
 * net_register_driver(NULL) clears every slot's driver (tests only);
 * attached netifs stay but are skipped until a driver returns.
 *
 * @param drv  Pointer to driver ops (must remain valid for kernel lifetime)
 */
void net_register_driver(const struct net_driver *drv);

/**
 * Remove the driver of one class and detach its netif (DHCP lease
 * released, netif removed). For tests and hot-unplug; a no-op when
 * the class has no driver.
 */
void net_unregister_class(enum net_if_class cls);

/**
 * The primary interface's driver: the default-route netif's driver
 * when one is attached, else the NET_IF_ETH driver, else NET_IF_USB.
 *
 * @return  Pointer to driver, or NULL if none registered
 */
const struct net_driver *net_get_driver(void);

/** The driver registered for one class, or NULL. */
const struct net_driver *net_get_driver_class(enum net_if_class cls);

#endif /* NET_DRIVER_H */
