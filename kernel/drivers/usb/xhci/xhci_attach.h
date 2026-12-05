/*
 * xhci_attach.h - Root-port hot-plug state machine (#309).
 *
 * Extracted from xhci_hcd_port_status so the pure state-transition
 * logic can be unit-tested without a live xHCI controller. The .c
 * side owns the MMIO read, the enumeration flag, and the log prints;
 * this header owns the decision of "what does usb_core see?" given
 * (current phase, raw PORTSC CCS+speed).
 *
 *   WAIT_RECONNECT Initial state. No device attach observed yet.
 *                  Report disconnected until CCS rises; a device
 *                  already attached at init is therefore reported as
 *                  a fresh attach on the first poll.
 *   FRESH          Attach observed; pass through raw CCS/speed to
 *                  usb_core. Stays in FRESH thereafter — a future
 *                  disconnect reports disconnected.
 *
 * A third state, STALE, hid the device Linux had enumerated before a
 * kexec until it was re-plugged. It was removed with Jetson kexec boot
 * (#1252): every boot now powers XUSB up from cold, so nothing on the
 * bus was enumerated before SLM-OS.
 */

#ifndef XHCI_ATTACH_H
#define XHCI_ATTACH_H

#include "usb.h"
#include "xhci_regs.h"

#include <stdbool.h>
#include <stdint.h>

enum xhci_attach_phase {
    XHCI_ATTACH_WAIT_RECONNECT = 0,
    XHCI_ATTACH_FRESH,
};

struct xhci_attach_result {
    enum xhci_attach_phase next_state;
    bool                   report_connected;
    enum usb_speed         report_speed;
    bool                   transitioned;   /* true iff next_state != in */
};

/*
 * Pure state-transition step. Caller passes the current phase plus
 * the raw (connected, speed) decoded from PORTSC; gets back the new
 * phase and the (connected, speed) that should be surfaced to
 * usb_core. No MMIO, no logging, no globals.
 */
static inline struct xhci_attach_result
xhci_attach_step(enum xhci_attach_phase state,
                 bool raw_connected,
                 enum usb_speed raw_speed)
{
    struct xhci_attach_result r = {
        .next_state       = state,
        .report_connected = false,
        .report_speed     = USB_SPEED_UNKNOWN,
        .transitioned     = false,
    };

    switch (state) {
    case XHCI_ATTACH_WAIT_RECONNECT:
        if (raw_connected) {
            r.next_state       = XHCI_ATTACH_FRESH;
            r.transitioned     = true;
            r.report_connected = true;
            r.report_speed     = raw_speed;
        }
        /* Otherwise report disconnected and stay in WAIT_RECONNECT. */
        return r;

    case XHCI_ATTACH_FRESH:
        /* Pass through raw CCS/speed. Once FRESH, stay FRESH — a
         * disconnect reports disconnected and a later attach is
         * passed straight through. */
        r.report_connected = raw_connected;
        r.report_speed     = raw_speed;
        return r;
    }

    /* Unreachable — enum exhausted. Defensive: report disconnected. */
    return r;
}

/*
 * Cold-boot root-port pick (#1084). After a UEFI-direct boot SLM-OS
 * powers the controller up itself, so nothing on the bus has been
 * enumerated by anyone this power cycle. A USB2 port that sees a device
 * reports CCS=1 with PED=0 and no speed until software resets it
 * (xHCI 1.2 §4.19.1.1), so the fallback scan (xhci_locate_usb2_port),
 * which keys on a decoded speed, finds nothing.
 *
 * Returns the lowest xHCI port index in [usb2_first, usb2_first +
 * usb2_count) whose PORTSC has CCS set, or 0xFF if none does. On the
 * Orin Nano developer kit that is the onboard hub on usb2-1.
 */
static inline uint8_t xhci_pick_cold_usb2_port(const uint32_t *portsc,
                                               uint8_t nports,
                                               uint8_t usb2_first,
                                               uint8_t usb2_count)
{
    for (uint32_t p = usb2_first;
         p < (uint32_t)usb2_first + usb2_count && p < nports; p++) {
        if (portsc[p] & XHCI_PORTSC_CCS) {
            return (uint8_t)p;
        }
    }
    return 0xFF;
}

#endif /* XHCI_ATTACH_H */
