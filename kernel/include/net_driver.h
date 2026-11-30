/**
 * Network Driver Abstraction for SLM-OS
 *
 * Lightweight driver ops struct that decouples the lwIP netif adapter
 * (lwip_slm.c) from any specific hardware driver. Each platform
 * registers its driver via net_register_driver() before net_init().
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
};

/**
 * Register a network driver.
 *
 * Must be called before net_init(). Only one driver can be active.
 *
 * @param drv  Pointer to driver ops (must remain valid for kernel lifetime)
 */
void net_register_driver(const struct net_driver *drv);

/**
 * Register `drv` and refuse every later net_register_driver() of a
 * different driver (counted by net_driver_refused_registrations()).
 * Interim switch for the RJ45 driver on Jetson (#25 C2) until the
 * multi-netif work (#25 C3) replaces it. NULL lifts the restriction
 * and leaves no driver registered (tests).
 */
void net_register_driver_exclusive(const struct net_driver *drv);
uint32_t net_driver_refused_registrations(void);

/**
 * Get the currently registered network driver.
 *
 * @return  Pointer to active driver, or NULL if none registered
 */
const struct net_driver *net_get_driver(void);

#endif /* NET_DRIVER_H */
