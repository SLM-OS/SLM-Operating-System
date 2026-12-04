/*
 * xhci_device.c - Phase 3A Step 5 (port scan + slot / address management)
 *                 and Step 7a (endpoint_configure) of #266.
 *
 * Implements:
 *   - xhci_hcd_port_status / xhci_hcd_port_reset  (Step 5a)
 *   - xhci_hcd_device_open / xhci_hcd_device_close (Step 5b)
 *   - xhci_hcd_endpoint_configure                 (Step 7a)
 *
 * Port and slot ABI references:
 *   xHCI 1.2 §4.19   Port reset sequence + PORTSC semantics
 *   xHCI 1.2 §4.6.3  ENABLE_SLOT
 *   xHCI 1.2 §4.6.5  ADDRESS_DEVICE
 *   xHCI 1.2 §4.6.6  CONFIGURE_ENDPOINT
 *   xHCI 1.2 §6.2    Context layouts (see xhci_ctx.h)
 *
 * Scope:
 *   Single root device on port 0, USB 2.0 high/full/low speed only.
 *   usb_core guarantees single-threaded access, so there is no
 *   locking here beyond what the MMIO write ordering already
 *   provides.
 */

#include "xhci_internal.h"
#include "xhci_regs.h"
#include "xhci_ring.h"
#include "xhci_trb.h"
#include "xhci_ctx.h"
#include "xhci_attach.h"
#include "usb.h"
#include "ncmem.h"
#include "debug.h"
#include "timer.h"
#include "spinlock.h"   /* dsb() */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#if defined(PLATFORM_JETSON_ORIN_NANO)

/*
 * Tegra234 exposes USB2 root-hub ports at xHCI ports 5..8
 * (linux-xhci-tegra.c tegra234_soc.ports.usb2.offset = 4). Linux's
 * tegra_xhci_hub_control() powers the matching UTMI pad back on
 * around USB2 reset/resume operations. Without that, a port can stay
 * logically connected while the USB2 pad remains powered down (seen on
 * the former kexec path, #1252).
 *
 * This helper mirrors the narrow part of Linux's path that is easy to
 * express locally: map the active USB2 lane to XUSB host mode and
 * clear the bias/pad power-down bits before root-port recovery.
 */
#define TEGRA_XUSB_USB2_PORT_OFFSET         4u
#define TEGRA_XUSB_USB2_PORT_COUNT          4u
#define XHCI_MAX_SCAN_PORTS                 16u
#define XUSB_PADCTL_USB2_PAD_MUX           0x004u
#define XUSB_PADCTL_USB2_PORT_CAP          0x008u
#define XUSB_PADCTL_USB2_OTG_PADX_CTL0(x)  (0x088u + ((x) * 0x40u))
#define XUSB_PADCTL_USB2_OTG_PADX_CTL1(x)  (0x08cu + ((x) * 0x40u))
#define XUSB_PADCTL_USB2_BIAS_PAD_CTL0     0x284u
#define USB2_PORT_SHIFT(x)                 ((x) * 2u)
#define USB2_PORT_MASK                     0x3u
#define PORT_XUSB                          0x1u
#define PORTX_CAP_SHIFT(x)                ((x) * 4u)
#define PORT_CAP_MASK                      0x3u
#define PORT_CAP_HOST                      0x1u
#define TERM_SEL                           (1u << 25)
#define USB2_OTG_PD                        (1u << 26)
#define USB2_OTG_PD_DR                     (1u << 2)
#define USB2_OTG_PD_ZI                     (1u << 29)
#define BIAS_PAD_PD                        (1u << 11)

/* -------------------------------------------------------------------------- */
/* Per-device state pool. Minimal hub support needs two live devices at once:
 * the upstream hub and one downstream child. */
/* -------------------------------------------------------------------------- */

static struct xhci_device xhci_dev_pool[2];

/* Scratch transfer-ring storage. Each ring occupies one entry here so
 * device_close has a stable teardown path without dynamic allocation.
 * Index 0 is EP0's ring, 1+ are allocated lazily by endpoint_configure. */
#define XHCI_DEV_MAX_RINGS          8
static struct xhci_ring xhci_ring_pool[XHCI_DEV_MAX_RINGS];
static bool             xhci_ring_in_use[XHCI_DEV_MAX_RINGS];
/* One-shot Jetson bring-up workaround: power-cycle the UTMI pad once
 * before the first full-speed root device is opened. */
static bool             xhci_fullspeed_power_cycle_once = true;

static void xhci_try_power_cycle_port(uint8_t pidx, const char *why);
static void xhci_build_input_ctx_for_address(struct xhci_device *d,
                                             const struct usb_device *dev,
                                             uintptr_t ep0_ring_phys);

static struct xhci_ring *xhci_ring_pool_alloc(void)
{
    for (unsigned i = 0; i < XHCI_DEV_MAX_RINGS; i++) {
        if (!xhci_ring_in_use[i]) {
            xhci_ring_in_use[i] = true;
            memset(&xhci_ring_pool[i], 0, sizeof(xhci_ring_pool[i]));
            return &xhci_ring_pool[i];
        }
    }
    return NULL;
}

static void xhci_ring_pool_free(struct xhci_ring *r)
{
    for (unsigned i = 0; i < XHCI_DEV_MAX_RINGS; i++) {
        if (&xhci_ring_pool[i] == r) {
            xhci_ring_in_use[i] = false;
            return;
        }
    }
}

static struct xhci_device *xhci_dev_pool_alloc(void)
{
    for (unsigned i = 0; i < sizeof(xhci_dev_pool) / sizeof(xhci_dev_pool[0]); i++) {
        if (!xhci_dev_pool[i].valid) {
            memset(&xhci_dev_pool[i], 0, sizeof(xhci_dev_pool[i]));
            xhci_dev_pool[i].valid = true;
            return &xhci_dev_pool[i];
        }
    }
    return NULL;
}

static void xhci_dev_pool_free(struct xhci_device *d)
{
    if (d == NULL) return;
    for (unsigned dci = 0; dci < 32; dci++) {
        if (d->ep_rings[dci] != NULL) {
            xhci_ring_pool_free(d->ep_rings[dci]);
            d->ep_rings[dci] = NULL;
        }
    }
    d->valid = false;
}

/* -------------------------------------------------------------------------- */
/* PORTSC decode (Step 5a) — pure logic, unit-testable                         */
/* -------------------------------------------------------------------------- */

bool xhci_decode_portsc(uint32_t portsc,
                        bool *connected,
                        enum usb_speed *speed)
{
    bool c = (portsc & XHCI_PORTSC_CCS) != 0;
    uint32_t sp = (portsc & XHCI_PORTSC_SPEED_MASK) >> XHCI_PORTSC_SPEED_SHIFT;

    enum usb_speed s = USB_SPEED_UNKNOWN;
    bool known = true;
    if (!c) {
        s = USB_SPEED_UNKNOWN;
    } else {
        switch (sp) {
        case XHCI_PORTSC_SPEED_FULL:  s = USB_SPEED_FULL;  break;
        case XHCI_PORTSC_SPEED_LOW:   s = USB_SPEED_LOW;   break;
        case XHCI_PORTSC_SPEED_HIGH:  s = USB_SPEED_HIGH;  break;
        case XHCI_PORTSC_SPEED_SUPER: s = USB_SPEED_SUPER; break;
        default:
            /* Unknown / reserved — surface as UNKNOWN, not a hard
             * failure, so a flaky reset still lets the caller log and
             * retry. */
            s = USB_SPEED_UNKNOWN;
            known = false;
            break;
        }
    }

    if (connected) *connected = c;
    if (speed)     *speed     = s;
    return known;
}

/*
 * Phase 3A's usb_core has a single-root-device model and always calls
 * port_status(0) / port_reset(0). Tegra234's xHCI exposes 8 ports
 * that mix USB 3.x SuperSpeed with USB 2.0 high/full/low, and the
 * physical dongle can be on any of them. We scan for the first USB 2
 * port with a connected device and remember its 0-based PORTSC
 * index, so the driver-internal "port 0" routes to the right PORTSC
 * register on port_reset as well.
 */
static uint8_t xhci_active_port = 0xFF;  /* 0xFF = not yet located */
static uint32_t xhci_active_portsc = 0;
static uint32_t xhci_initial_portsc = 0;
static enum usb_speed xhci_prereset_speed = USB_SPEED_UNKNOWN;
static bool xhci_skip_next_port_reset = false;
static bool xhci_force_connected_disabled_reset = false;
static bool xhci_force_enabled_port_reset = false;

static uint32_t xhci_ack_port_changes(uint8_t pidx, uint32_t portsc,
                                      const char *why);

static uint32_t xhci_port_state_to_neutral(uint32_t portsc)
{
    return xhci_portsc_neutral(portsc);
}

static uint32_t xhci_resume_usb2_port_to_u0(uint8_t pidx, uint32_t portsc,
                                            const char *why)
{
    bool connected = false;
    enum usb_speed speed = USB_SPEED_UNKNOWN;
    (void)xhci_decode_portsc(portsc, &connected, &speed);

    uint32_t pls = (portsc & XHCI_PORTSC_PLS_MASK) >> XHCI_PORTSC_PLS_SHIFT;
    if (!connected || !(portsc & XHCI_PORTSC_PED) || speed > USB_SPEED_HIGH) {
        return portsc;
    }

    if (pls == XHCI_PLS_U3) {
        uint32_t write = (xhci_port_state_to_neutral(portsc) &
                          ~XHCI_PORTSC_PLS_MASK) |
                         (XHCI_PLS_RESUME << XHCI_PORTSC_PLS_SHIFT) |
                         XHCI_PORTSC_LWS;
        xhci_op_w32(XHCI_OP_PORTSC(pidx), write);

        uint64_t start = timer_get_count();
        uint64_t ticks = timer_get_frequency() / 20; /* 50 ms USB2 resume signal */
        while (timer_get_count() - start < ticks) { }

        uint32_t resumed = xhci_op_r32(XHCI_OP_PORTSC(pidx));
        resumed = xhci_ack_port_changes(pidx, resumed, why);
        uint32_t resumed_pls =
            (resumed & XHCI_PORTSC_PLS_MASK) >> XHCI_PORTSC_PLS_SHIFT;
        INFO("xhci: PORTSC[%u] request-resume for %s (0x%08x -> 0x%08x, pls %u -> %u)",
             pidx, why, (unsigned)portsc, (unsigned)resumed,
             (unsigned)pls, (unsigned)resumed_pls);
        return resumed;
    }

    if (pls == XHCI_PLS_RESUME) {
        uint32_t u0 = (xhci_port_state_to_neutral(portsc) &
                       ~XHCI_PORTSC_PLS_MASK) |
                      (XHCI_PLS_U0 << XHCI_PORTSC_PLS_SHIFT) |
                      XHCI_PORTSC_LWS;
        xhci_op_w32(XHCI_OP_PORTSC(pidx), u0);

        uint64_t u0_start = timer_get_count();
        uint64_t u0_ticks = timer_get_frequency() / 100; /* 10 ms settle */
        while (timer_get_count() - u0_start < u0_ticks) { }

        uint32_t final_sc = xhci_op_r32(XHCI_OP_PORTSC(pidx));
        uint32_t final_pls =
            (final_sc & XHCI_PORTSC_PLS_MASK) >> XHCI_PORTSC_PLS_SHIFT;
        INFO("xhci: PORTSC[%u] finish-resume for %s (0x%08x -> 0x%08x, pls %u -> %u)",
             pidx, why, (unsigned)portsc, (unsigned)final_sc,
             (unsigned)pls, (unsigned)final_pls);
        if (final_pls != XHCI_PLS_U0) {
            WARN("xhci: PORTSC[%u] did not reach U0 after finish-resume (%s, portsc=0x%08x)",
                 pidx, why, (unsigned)final_sc);
        }
        uint32_t cleaned = xhci_ack_port_changes(pidx, final_sc, why);
        if (cleaned != final_sc) {
            INFO("xhci: PORTSC[%u] post-resume change-ack for %s "
                 "(0x%08x -> 0x%08x)",
                 pidx, why, (unsigned)final_sc, (unsigned)cleaned);
        }
        return cleaned;
    }

    return portsc;
}

static uint32_t xhci_padctl_r32(uint32_t off)
{
    volatile uint8_t *base = (volatile uint8_t *)TEGRA_XUSB_PADCTL_BASE;
    return *(volatile uint32_t *)(base + off);
}

static void xhci_padctl_w32(uint32_t off, uint32_t v)
{
    volatile uint8_t *base = (volatile uint8_t *)TEGRA_XUSB_PADCTL_BASE;
    *(volatile uint32_t *)(base + off) = v;
}

static bool xhci_active_usb2_lane(unsigned *lane_out)
{
    if (xhci_active_port < TEGRA_XUSB_USB2_PORT_OFFSET) {
        return false;
    }

    unsigned lane = (unsigned)xhci_active_port - TEGRA_XUSB_USB2_PORT_OFFSET;
    if (lane >= TEGRA_XUSB_USB2_PORT_COUNT) {
        return false;
    }

    if (lane_out) {
        *lane_out = lane;
    }
    return true;
}

static void tegra_xusb_utmi_pad_power_on_active_lane(const char *why)
{
    unsigned lane = 0;
    if (!xhci_active_usb2_lane(&lane)) {
        return;
    }

    uint32_t mux_before  = xhci_padctl_r32(XUSB_PADCTL_USB2_PAD_MUX);
    uint32_t cap_before  = xhci_padctl_r32(XUSB_PADCTL_USB2_PORT_CAP);
    uint32_t bias_before = xhci_padctl_r32(XUSB_PADCTL_USB2_BIAS_PAD_CTL0);
    uint32_t ctl0_before = xhci_padctl_r32(XUSB_PADCTL_USB2_OTG_PADX_CTL0(lane));
    uint32_t ctl1_before = xhci_padctl_r32(XUSB_PADCTL_USB2_OTG_PADX_CTL1(lane));

    uint32_t mux = mux_before;
    mux &= ~(USB2_PORT_MASK << USB2_PORT_SHIFT(lane));
    mux |= (PORT_XUSB << USB2_PORT_SHIFT(lane));
    xhci_padctl_w32(XUSB_PADCTL_USB2_PAD_MUX, mux);

    uint32_t cap = cap_before;
    cap &= ~(PORT_CAP_MASK << PORTX_CAP_SHIFT(lane));
    cap |= (PORT_CAP_HOST << PORTX_CAP_SHIFT(lane));
    xhci_padctl_w32(XUSB_PADCTL_USB2_PORT_CAP, cap);

    uint32_t bias = bias_before & ~BIAS_PAD_PD;
    xhci_padctl_w32(XUSB_PADCTL_USB2_BIAS_PAD_CTL0, bias);

    uint64_t start = timer_get_count();
    uint64_t delay = (timer_get_frequency() + 499999ULL) / 500000ULL; /* ~2 us */
    while (timer_get_count() - start < delay) { }

    uint32_t ctl0 = ctl0_before & ~(USB2_OTG_PD | USB2_OTG_PD_ZI);
    ctl0 |= TERM_SEL;
    xhci_padctl_w32(XUSB_PADCTL_USB2_OTG_PADX_CTL0(lane), ctl0);

    uint32_t ctl1 = ctl1_before & ~USB2_OTG_PD_DR;
    xhci_padctl_w32(XUSB_PADCTL_USB2_OTG_PADX_CTL1(lane), ctl1);
    dsb(sy);

    INFO("xhci: %s UTMI lane %u mux 0x%08x->0x%08x cap 0x%08x->0x%08x "
         "bias 0x%08x->0x%08x ctl0 0x%08x->0x%08x ctl1 0x%08x->0x%08x",
         why ? why : "powered",
         lane,
         (unsigned)mux_before, (unsigned)xhci_padctl_r32(XUSB_PADCTL_USB2_PAD_MUX),
         (unsigned)cap_before, (unsigned)xhci_padctl_r32(XUSB_PADCTL_USB2_PORT_CAP),
         (unsigned)bias_before, (unsigned)xhci_padctl_r32(XUSB_PADCTL_USB2_BIAS_PAD_CTL0),
         (unsigned)ctl0_before, (unsigned)xhci_padctl_r32(XUSB_PADCTL_USB2_OTG_PADX_CTL0(lane)),
         (unsigned)ctl1_before, (unsigned)xhci_padctl_r32(XUSB_PADCTL_USB2_OTG_PADX_CTL1(lane)));
}

static void tegra_xusb_utmi_pad_power_cycle_active_lane(const char *why)
{
    unsigned lane = 0;
    if (!xhci_active_usb2_lane(&lane)) {
        return;
    }

    uint32_t ctl0_before = xhci_padctl_r32(XUSB_PADCTL_USB2_OTG_PADX_CTL0(lane));
    uint32_t ctl1_before = xhci_padctl_r32(XUSB_PADCTL_USB2_OTG_PADX_CTL1(lane));

    uint32_t ctl0_off = ctl0_before | USB2_OTG_PD | USB2_OTG_PD_ZI;
    uint32_t ctl1_off = ctl1_before | USB2_OTG_PD_DR;
    xhci_padctl_w32(XUSB_PADCTL_USB2_OTG_PADX_CTL0(lane), ctl0_off);
    xhci_padctl_w32(XUSB_PADCTL_USB2_OTG_PADX_CTL1(lane), ctl1_off);
    dsb(sy);

    uint64_t start = timer_get_count();
    uint64_t ticks = timer_get_frequency() / 100; /* ~10 ms */
    while (timer_get_count() - start < ticks) { }

    tegra_xusb_utmi_pad_power_on_active_lane(why ? why : "power-cycled");

    INFO("xhci: UTMI lane %u power-cycle ctl0 0x%08x->0x%08x ctl1 0x%08x->0x%08x",
         lane,
         (unsigned)ctl0_before, (unsigned)ctl0_off,
         (unsigned)ctl1_before, (unsigned)ctl1_off);
}

/*
 * Hot-plug state: WAIT_RECONNECT at boot → FRESH once CCS is seen set.
 * Transitions live in xhci_attach.h so they can be unit-tested.
 * Related: issue #309; the former STALE state is described there.
 */
static enum xhci_attach_phase xhci_attach_state = XHCI_ATTACH_WAIT_RECONNECT;

static const char *xhci_attach_phase_str(enum xhci_attach_phase state)
{
    switch (state) {
    case XHCI_ATTACH_WAIT_RECONNECT: return "WAIT_RECONNECT";
    case XHCI_ATTACH_FRESH:          return "FRESH";
    }
    return "UNKNOWN";
}

static const char *xhci_speed_str(enum usb_speed speed)
{
    switch (speed) {
    case USB_SPEED_LOW:      return "low";
    case USB_SPEED_FULL:     return "full";
    case USB_SPEED_HIGH:     return "high";
    case USB_SPEED_SUPER:    return "super";
    case USB_SPEED_UNKNOWN:  return "unknown";
    }
    return "?";
}

static const char *xhci_slot_state_str(uint32_t state)
{
    switch (state) {
    case 0: return "disabled";
    case 1: return "default";
    case 2: return "addressed";
    case 3: return "configured";
    default: return "?";
    }
}

static const char *xhci_ep_state_str(uint32_t state)
{
    switch (state & XHCI_EP_DW0_STATE_MASK) {
    case 0: return "disabled";
    case 1: return "running";
    case 2: return "halted";
    case 3: return "stopped";
    case 4: return "error";
    default: return "?";
    }
}

static const char *xhci_ctrl_stage_str(uint8_t stage)
{
    switch (stage) {
    case 1: return "setup";
    case 2: return "data";
    case 3: return "status";
    default: return "none";
    }
}

static void xhci_log_one_devctx_snapshot(const char *tag, const char *which,
                                         void *devctx)
{
    if (devctx == NULL) {
        return;
    }

    bool cz = xhci_caps_cached.ctx_64;
    uint32_t slot0 = *xhci_dev_slot_dw(devctx, 0);
    uint32_t slot1 = *xhci_dev_slot_dw(devctx, 1);
    uint32_t slot2 = *xhci_dev_slot_dw(devctx, 2);
    uint32_t slot3 = *xhci_dev_slot_dw(devctx, 3);
    uint32_t ep00  = *xhci_dev_ep_dw(devctx, XHCI_DCI_EP0, 0, cz);
    uint32_t ep01  = *xhci_dev_ep_dw(devctx, XHCI_DCI_EP0, 1, cz);
    uint32_t ep02  = *xhci_dev_ep_dw(devctx, XHCI_DCI_EP0, 2, cz);
    uint32_t ep03  = *xhci_dev_ep_dw(devctx, XHCI_DCI_EP0, 3, cz);
    uint32_t ep04  = *xhci_dev_ep_dw(devctx, XHCI_DCI_EP0, 4, cz);
    uint32_t route = slot0 & XHCI_SLOT_DW0_ROUTE_MASK;
    uint32_t speed = (slot0 & XHCI_SLOT_DW0_SPEED_MASK) >> XHCI_SLOT_DW0_SPEED_SHIFT;
    uint32_t ctxent = (slot0 & XHCI_SLOT_DW0_CTXENT_MASK) >> XHCI_SLOT_DW0_CTXENT_SHIFT;
    uint32_t root_port = (slot1 & XHCI_SLOT_DW1_ROOT_PORT_MASK) >> XHCI_SLOT_DW1_ROOT_PORT_SHIFT;
    uint32_t addr = slot3 & XHCI_SLOT_DW3_ADDR_MASK;
    uint32_t state = (slot3 & XHCI_SLOT_DW3_STATE_MASK) >> XHCI_SLOT_DW3_STATE_SHIFT;
    uint32_t ep0_state = ep00 & XHCI_EP_DW0_STATE_MASK;
    uint32_t ep0_type = (ep01 & XHCI_EP_DW1_EPTYPE_MASK) >> XHCI_EP_DW1_EPTYPE_SHIFT;
    uint32_t ep0_mps = (ep01 & XHCI_EP_DW1_MAXPKT_MASK) >> XHCI_EP_DW1_MAXPKT_SHIFT;
    uint64_t ep0_tr = ((uint64_t)ep03 << 32) | (ep02 & ~0xFULL);
    uint32_t ep0_dcs = ep02 & 0x1U;

    INFO("xhci: %s %s devctx=%p slot route=0x%x speed=%u ctx=%u root=%u addr=%u state=%s"
         " dw0=0x%08x dw1=0x%08x dw2=0x%08x dw3=0x%08x",
         tag, which, devctx,
         (unsigned)route, (unsigned)speed, (unsigned)ctxent,
         (unsigned)root_port, (unsigned)addr,
         xhci_slot_state_str(state),
         (unsigned)slot0, (unsigned)slot1,
         (unsigned)slot2, (unsigned)slot3);
    INFO("xhci: %s %s devctx ep0 state=%s type=%u mps=%u tr=0x%lx dcs=%u avg=%u"
         " dw0=0x%08x dw1=0x%08x dw2=0x%08x dw3=0x%08x dw4=0x%08x",
         tag, which,
         xhci_ep_state_str(ep0_state), (unsigned)ep0_type,
         (unsigned)ep0_mps, (unsigned long)ep0_tr,
         (unsigned)ep0_dcs,
         (unsigned)(ep04 & XHCI_EP_DW4_AVG_TRB_LEN_MASK),
         (unsigned)ep00, (unsigned)ep01, (unsigned)ep02,
         (unsigned)ep03, (unsigned)ep04);
}

static void xhci_log_devctx_snapshot(struct xhci_device *d, const char *tag)
{
    if (d == NULL) {
        return;
    }

    xhci_log_one_devctx_snapshot(tag, "local", d->dev_ctx);
}

static bool xhci_connected_disabled_port(uint32_t portsc)
{
    bool connected = false;
    enum usb_speed speed = USB_SPEED_UNKNOWN;
    bool decoded = xhci_decode_portsc(portsc, &connected, &speed);

    if (!connected || (portsc & XHCI_PORTSC_PED) || !decoded) {
        return false;
    }

    return speed == USB_SPEED_FULL || speed == USB_SPEED_LOW ||
           speed == USB_SPEED_HIGH;
}

static bool xhci_connected_enabled_u0_port(uint32_t portsc)
{
    bool connected = false;
    enum usb_speed speed = USB_SPEED_UNKNOWN;
    bool decoded = xhci_decode_portsc(portsc, &connected, &speed);
    uint32_t pls = (portsc & XHCI_PORTSC_PLS_MASK) >> XHCI_PORTSC_PLS_SHIFT;

    if (!connected || !(portsc & XHCI_PORTSC_PED) || !decoded) {
        return false;
    }

    if (pls != XHCI_PLS_U0) {
        return false;
    }

    return speed == USB_SPEED_FULL || speed == USB_SPEED_LOW ||
           speed == USB_SPEED_HIGH;
}

static uint32_t xhci_ack_port_changes(uint8_t pidx, uint32_t portsc,
                                      const char *why)
{
    uint32_t change = portsc & XHCI_PORTSC_RW1CS_MASK;
    if (!change) {
        return portsc;
    }

    uint32_t ack = xhci_port_state_to_neutral(portsc) | change;
    xhci_op_w32(XHCI_OP_PORTSC(pidx), ack);

    uint64_t settle_start = timer_get_count();
    uint64_t settle_ticks = timer_get_frequency() / 100;  /* 10 ms */
    while (timer_get_count() - settle_start < settle_ticks) { }

    uint32_t after = xhci_op_r32(XHCI_OP_PORTSC(pidx));
    INFO("xhci: PORTSC[%u] acked change bits for %s (0x%08x -> 0x%08x)",
         (unsigned)pidx, why, (unsigned)portsc, (unsigned)after);
    return after;
}

static uint8_t xhci_locate_usb2_port(void)
{
    for (uint8_t p = 0; p < xhci_caps_cached.max_ports; p++) {
        uint32_t sc = xhci_op_r32(XHCI_OP_PORTSC(p));
        bool c = false;
        enum usb_speed s = USB_SPEED_UNKNOWN;
        bool decoded = xhci_decode_portsc(sc, &c, &s);
        INFO("xhci: port %u portsc=0x%08x connected=%u speed=%u",
             p, (unsigned)sc, (unsigned)c, (unsigned)s);
        if (c && decoded &&
            (s == USB_SPEED_FULL || s == USB_SPEED_LOW ||
             s == USB_SPEED_HIGH)) {
            xhci_active_portsc  = sc;
            xhci_initial_portsc = sc;
            xhci_prereset_speed = s;
            return p;
        }
    }
    return 0xFF;
}

bool xhci_hcd_port_status(uint8_t port, bool *connected, enum usb_speed *speed)
{
    if (!xhci_live) return false;
    if (port != 0) return false;   /* Phase 3A: one logical port only. */

    if (xhci_active_port == 0xFF) {
        /* UEFI-direct (#1084; the only Jetson boot since #1252):
         * SLM-OS powered the controller up from cold, so a connected
         * port is a fresh attach that still needs its first reset. */
        uint32_t sc[XHCI_MAX_SCAN_PORTS] = {0};
        uint8_t n = xhci_caps_cached.max_ports;
        if (n > XHCI_MAX_SCAN_PORTS) {
            n = XHCI_MAX_SCAN_PORTS;
        }
        for (uint8_t p = 0; p < n; p++) {
            sc[p] = xhci_op_r32(XHCI_OP_PORTSC(p));
        }
        uint8_t p = xhci_pick_cold_usb2_port(sc, n,
                                             TEGRA_XUSB_USB2_PORT_OFFSET,
                                             TEGRA_XUSB_USB2_PORT_COUNT);
        if (p != 0xFF) {
            xhci_active_port = p;
            xhci_active_portsc = sc[p];
            xhci_initial_portsc = sc[p];
            xhci_prereset_speed = USB_SPEED_UNKNOWN;
            xhci_attach_state = XHCI_ATTACH_FRESH;
            INFO("xhci: cold boot — device on USB2 PORTSC[%u]=0x%08x, "
                 "enumerating", (unsigned)p, (unsigned)sc[p]);
        }
    }

    if (xhci_active_port == 0xFF) {
        xhci_active_port = xhci_locate_usb2_port();
        if (xhci_active_port == 0xFF) {
            /* No device anywhere at init — any future CCS=1 is a
             * fresh attach. */
            xhci_attach_state = XHCI_ATTACH_WAIT_RECONNECT;
            if (connected) *connected = false;
            if (speed)     *speed     = USB_SPEED_UNKNOWN;
            INFO("xhci: no USB 2.0 device found across %u ports",
                 (unsigned)xhci_caps_cached.max_ports);
            return true;
        }
        /* The cold pick above found no CCS on a USB2 port, but this
         * scan found a device with a decoded speed. The state machine
         * starts in WAIT_RECONNECT, so the attach_step below reports it
         * as a fresh attach on this same call. */
        INFO("xhci: USB 2.0 device attached at init on PORTSC[%u] — "
             "enumerating",
             xhci_active_port);
    }

    uint32_t portsc = xhci_op_r32(XHCI_OP_PORTSC(xhci_active_port));
    xhci_active_portsc = portsc;
    bool c = false;
    enum usb_speed s = USB_SPEED_UNKNOWN;
    (void)xhci_decode_portsc(portsc, &c, &s);

    enum xhci_attach_phase prev = xhci_attach_state;
    struct xhci_attach_result r = xhci_attach_step(prev, c, s);
    xhci_attach_state = r.next_state;

    if (r.transitioned) {
        if (prev == XHCI_ATTACH_WAIT_RECONNECT &&
            r.next_state == XHCI_ATTACH_FRESH) {
            INFO("xhci: fresh USB attach on PORTSC[%u]",
                 (unsigned)xhci_active_port);
            xhci_prereset_speed = s;
            xhci_force_connected_disabled_reset = false;
        }
    }

    if (connected) *connected = r.report_connected;
    if (speed)     *speed     = r.report_speed;
    return true;
}

void xhci_dump_port_state(void)
{
    if (!xhci_live) {
        return;
    }

    uart_printf("  attach_state=%s active_port=%s",
                xhci_attach_phase_str(xhci_attach_state),
                xhci_active_port == 0xFF ? "unset" : "");
    if (xhci_active_port != 0xFF) {
        uart_printf("%u initial_portsc=0x%08x last_portsc=0x%08x prereset_speed=%s",
                    (unsigned)xhci_active_port,
                    (unsigned)xhci_initial_portsc,
                    (unsigned)xhci_active_portsc,
                    xhci_speed_str(xhci_prereset_speed));
    }
    uart_puts("\r\n");

    for (uint8_t p = 0; p < xhci_caps_cached.max_ports; p++) {
        uint32_t sc = xhci_op_r32(XHCI_OP_PORTSC(p));
        bool connected = false;
        enum usb_speed speed = USB_SPEED_UNKNOWN;
        bool decoded = xhci_decode_portsc(sc, &connected, &speed);
        uint32_t pls = (sc & XHCI_PORTSC_PLS_MASK) >> XHCI_PORTSC_PLS_SHIFT;
        uint32_t raw_speed = (sc & XHCI_PORTSC_SPEED_MASK) >> XHCI_PORTSC_SPEED_SHIFT;

        uart_printf("  PORTSC[%u]=0x%08x ccs=%u ped=%u pp=%u csc=%u pec=%u prc=%u pls=%u raw_speed=%u decoded=%u speed=%s%s\r\n",
                    (unsigned)p, (unsigned)sc,
                    (sc & XHCI_PORTSC_CCS) ? 1u : 0u,
                    (sc & XHCI_PORTSC_PED) ? 1u : 0u,
                    (sc & XHCI_PORTSC_PP)  ? 1u : 0u,
                    (sc & XHCI_PORTSC_CSC) ? 1u : 0u,
                    (sc & XHCI_PORTSC_PEC) ? 1u : 0u,
                    (sc & XHCI_PORTSC_PRC) ? 1u : 0u,
                    (unsigned)pls,
                    (unsigned)raw_speed,
                    decoded ? 1u : 0u,
                    xhci_speed_str(speed),
                    p == xhci_active_port ? "  <active>" : "");
    }
}

void xhci_dump_device_state(void)
{
    bool cz = xhci_caps_cached.ctx_64;

    if (xhci_last_ctrl_diag.valid) {
        uart_printf("  last ctrl: slot=%u dci=%u req=0x%02x type=0x%02x "
                    "wValue=0x%04x wIndex=0x%04x wLength=%u stage=%s "
                    "done=%u timeout=%u cc=%u status=%d actual=%u residual=%u "
                    "trb=0x%08x%08x next=0x%08x%08x enqueue=%u pcs=%u\r\n",
                    (unsigned)xhci_last_ctrl_diag.slot_id,
                    (unsigned)xhci_last_ctrl_diag.dci,
                    (unsigned)xhci_last_ctrl_diag.request,
                    (unsigned)xhci_last_ctrl_diag.request_type,
                    (unsigned)xhci_last_ctrl_diag.value,
                    (unsigned)xhci_last_ctrl_diag.index,
                    (unsigned)xhci_last_ctrl_diag.length,
                    xhci_ctrl_stage_str(xhci_last_ctrl_diag.stage),
                    (unsigned)xhci_last_ctrl_diag.completed,
                    (unsigned)xhci_last_ctrl_diag.timed_out,
                    (unsigned)xhci_last_ctrl_diag.cc,
                    (int)xhci_last_ctrl_diag.status,
                    (unsigned)xhci_last_ctrl_diag.actual,
                    (unsigned)xhci_last_ctrl_diag.residual,
                    (unsigned)(xhci_last_ctrl_diag.trb_phys >> 32),
                    (unsigned)xhci_last_ctrl_diag.trb_phys,
                    (unsigned)(xhci_last_ctrl_diag.next_trb_phys >> 32),
                    (unsigned)xhci_last_ctrl_diag.next_trb_phys,
                    (unsigned)xhci_last_ctrl_diag.enqueue,
                    (unsigned)xhci_last_ctrl_diag.pcs);
    }
    if (xhci_last_cmd_diag.valid) {
        uart_printf("  last cmd: type=%u done=%u timeout=%u cc=%u slot=%u "
                    "USBSTS=0x%08x trb=0x%08x%08x\r\n",
                    (unsigned)xhci_last_cmd_diag.type,
                    (unsigned)xhci_last_cmd_diag.completed,
                    (unsigned)xhci_last_cmd_diag.timed_out,
                    (unsigned)xhci_last_cmd_diag.cc,
                    (unsigned)xhci_last_cmd_diag.slot_id,
                    (unsigned)xhci_last_cmd_diag.usbsts,
                    (unsigned)(xhci_last_cmd_diag.trb_phys >> 32),
                    (unsigned)xhci_last_cmd_diag.trb_phys);
    }

    for (unsigned i = 0; i < sizeof(xhci_dev_pool) / sizeof(xhci_dev_pool[0]); i++) {
        struct xhci_device *d = &xhci_dev_pool[i];
        if (!d->valid) {
            continue;
        }

        uart_printf("  dev[%u]: slot=%u root_port=%u dev_ctx=%p input_ctx=%p\r\n",
                    i, (unsigned)d->slot_id, (unsigned)d->root_port,
                    d->dev_ctx,
                    d->input_ctx);

        if (d->dev_ctx != NULL) {
            uint32_t slot0 = *xhci_dev_slot_dw(d->dev_ctx, 0);
            uint32_t slot1 = *xhci_dev_slot_dw(d->dev_ctx, 1);
            uint32_t slot2 = *xhci_dev_slot_dw(d->dev_ctx, 2);
            uint32_t slot3 = *xhci_dev_slot_dw(d->dev_ctx, 3);
            uint32_t ep00  = *xhci_dev_ep_dw(d->dev_ctx, XHCI_DCI_EP0, 0, cz);
            uint32_t ep01  = *xhci_dev_ep_dw(d->dev_ctx, XHCI_DCI_EP0, 1, cz);
            uint32_t ep02  = *xhci_dev_ep_dw(d->dev_ctx, XHCI_DCI_EP0, 2, cz);
            uint32_t ep03  = *xhci_dev_ep_dw(d->dev_ctx, XHCI_DCI_EP0, 3, cz);
            uint32_t ep04  = *xhci_dev_ep_dw(d->dev_ctx, XHCI_DCI_EP0, 4, cz);
            uint32_t route = slot0 & XHCI_SLOT_DW0_ROUTE_MASK;
            uint32_t speed = (slot0 & XHCI_SLOT_DW0_SPEED_MASK) >> XHCI_SLOT_DW0_SPEED_SHIFT;
            uint32_t ctxent = (slot0 & XHCI_SLOT_DW0_CTXENT_MASK) >> XHCI_SLOT_DW0_CTXENT_SHIFT;
            uint32_t root_port = (slot1 & XHCI_SLOT_DW1_ROOT_PORT_MASK) >> XHCI_SLOT_DW1_ROOT_PORT_SHIFT;
            uint32_t addr = slot3 & XHCI_SLOT_DW3_ADDR_MASK;
            uint32_t state = (slot3 & XHCI_SLOT_DW3_STATE_MASK) >> XHCI_SLOT_DW3_STATE_SHIFT;
            uint32_t ep0_state = ep00 & XHCI_EP_DW0_STATE_MASK;
            uint32_t ep0_type = (ep01 & XHCI_EP_DW1_EPTYPE_MASK) >> XHCI_EP_DW1_EPTYPE_SHIFT;
            uint32_t ep0_mps = (ep01 & XHCI_EP_DW1_MAXPKT_MASK) >> XHCI_EP_DW1_MAXPKT_SHIFT;
            uint64_t ep0_tr = ((uint64_t)ep03 << 32) | (ep02 & ~0xFULL);
            uint32_t ep0_dcs = ep02 & 0x1U;

            uart_printf("    slotctx route=0x%x speed=%u ctx=%u root=%u addr=%u state=%s"
                        " dw0=0x%08x dw1=0x%08x dw2=0x%08x dw3=0x%08x\r\n",
                        (unsigned)route, (unsigned)speed, (unsigned)ctxent,
                        (unsigned)root_port, (unsigned)addr,
                        xhci_slot_state_str(state),
                        (unsigned)slot0, (unsigned)slot1,
                        (unsigned)slot2, (unsigned)slot3);
            uart_printf("    ep0ctx state=%s type=%u mps=%u tr=0x%08x%08x dcs=%u avg=%u"
                        " dw0=0x%08x dw1=0x%08x dw2=0x%08x dw3=0x%08x dw4=0x%08x\r\n",
                        xhci_ep_state_str(ep0_state), (unsigned)ep0_type,
                        (unsigned)ep0_mps,
                        (unsigned)(ep0_tr >> 32), (unsigned)ep0_tr,
                        (unsigned)ep0_dcs,
                        (unsigned)(ep04 & XHCI_EP_DW4_AVG_TRB_LEN_MASK),
                        (unsigned)ep00, (unsigned)ep01, (unsigned)ep02,
                        (unsigned)ep03, (unsigned)ep04);
        }

        if (d->input_ctx != NULL) {
            uint32_t add = *xhci_in_control_dw(d->input_ctx, 1);
            uint32_t slot0 = *xhci_in_slot_dw(d->input_ctx, 0, cz);
            uint32_t slot1 = *xhci_in_slot_dw(d->input_ctx, 1, cz);
            uint32_t ep00  = *xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 0, cz);
            uint32_t ep01  = *xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 1, cz);
            uint32_t ep02  = *xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 2, cz);
            uint32_t ep03  = *xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 3, cz);
            uint32_t ep04  = *xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 4, cz);

            uart_printf("    inputctx add=0x%08x slot_dw0=0x%08x slot_dw1=0x%08x"
                        " ep0_dw0=0x%08x ep0_dw1=0x%08x ep0_dw2=0x%08x"
                        " ep0_dw3=0x%08x ep0_dw4=0x%08x\r\n",
                        (unsigned)add, (unsigned)slot0, (unsigned)slot1,
                        (unsigned)ep00, (unsigned)ep01, (unsigned)ep02,
                        (unsigned)ep03, (unsigned)ep04);
        }
    }
}

int xhci_hcd_port_reset(uint8_t port)
{
    if (!xhci_live) return -1;
    if (port != 0) return -1;
    if (xhci_active_port == 0xFF) {
        return -1;
    }

    tegra_xusb_utmi_pad_power_on_active_lane("pre-reset");

    uint32_t portsc = xhci_op_r32(XHCI_OP_PORTSC(xhci_active_port));
    bool connected_disabled =
        (xhci_attach_state == XHCI_ATTACH_FRESH &&
         xhci_connected_disabled_port(portsc));
    bool connected_enabled_u0 =
        (xhci_attach_state == XHCI_ATTACH_FRESH &&
         xhci_connected_enabled_u0_port(portsc));
    bool connected_now = false;
    enum usb_speed speed_now = USB_SPEED_UNKNOWN;
    bool force_connected_disabled_reset =
        connected_disabled && xhci_force_connected_disabled_reset;
    bool force_enabled_port_reset = xhci_force_enabled_port_reset;

    xhci_force_connected_disabled_reset = false;
    xhci_force_enabled_port_reset = false;
    (void)xhci_decode_portsc(portsc, &connected_now, &speed_now);

    if (connected_enabled_u0 && !force_enabled_port_reset) {
        xhci_active_portsc = portsc;
        INFO("xhci: reusing already-enabled U0 PORTSC[%u] (0x%08x)",
             (unsigned)xhci_active_port, (unsigned)portsc);
        return 0;
    }

    if (xhci_skip_next_port_reset ||
        (connected_disabled && !force_connected_disabled_reset)) {
        portsc = xhci_ack_port_changes(xhci_active_port, portsc,
                                       "connected-disabled reuse");
        portsc = xhci_resume_usb2_port_to_u0(xhci_active_port, portsc,
                                             "connected-disabled reuse");
        xhci_skip_next_port_reset = false;
        xhci_active_portsc = portsc;
        uint32_t pls =
            (portsc & XHCI_PORTSC_PLS_MASK) >> XHCI_PORTSC_PLS_SHIFT;
        if (!(portsc & XHCI_PORTSC_PED) ||
            (pls != XHCI_PLS_U0 && pls != XHCI_PLS_RESUME)) {
            WARN("xhci: connected-disabled reuse path degraded to PORTSC[%u]=0x%08x (ped=%u pls=%u) — falling back to reset-backed recovery",
                 (unsigned)xhci_active_port, (unsigned)portsc,
                 (unsigned)((portsc & XHCI_PORTSC_PED) ? 1u : 0u),
                 (unsigned)pls);
        } else if (force_enabled_port_reset) {
            INFO("xhci: forcing root-port reset on enabled PORTSC[%u] (0x%08x, pls=%u)",
                 (unsigned)xhci_active_port, (unsigned)xhci_active_portsc,
                 (unsigned)pls);
        } else {
            INFO("xhci: skipping root-port reset on connected-disabled PORTSC[%u] (0x%08x, pls=%u)",
                 (unsigned)xhci_active_port, (unsigned)xhci_active_portsc,
                 (unsigned)pls);
            return 0;
        }
    }

    if (force_connected_disabled_reset) {
        INFO("xhci: forcing root-port reset on connected-disabled PORTSC[%u] (0x%08x)",
             (unsigned)xhci_active_port, (unsigned)portsc);
        xhci_try_power_cycle_port(xhci_active_port, "pre-reset stale-port");
    }

    uint8_t pidx = xhci_active_port;
    uint64_t freq  = timer_get_frequency();
    uint64_t ticks = freq / 2;   /* 500 ms */

    for (unsigned attempt = 1; attempt <= 3; attempt++) {
        portsc = xhci_op_r32(XHCI_OP_PORTSC(pidx));
        portsc = xhci_ack_port_changes(pidx, portsc, "pre-reset cleanup");

        /*
         * PORTSC write discipline per §5.4.8: start from the neutral
         * value (no RW1CS change bits, and no PED — writing 1 there
         * disables the port), then set PR. The controller starts the
         * reset and signals completion by setting PRC.
         */
        uint32_t write = xhci_port_state_to_neutral(portsc) | XHCI_PORTSC_PR;
        xhci_op_w32(XHCI_OP_PORTSC(pidx), write);

        uint64_t start = timer_get_count();
        while (1) {
            uint32_t sc = xhci_op_r32(XHCI_OP_PORTSC(pidx));
            if ((sc & XHCI_PORTSC_PRC) && !(sc & XHCI_PORTSC_PR)) {
                uint32_t ack = xhci_port_state_to_neutral(sc) |
                               XHCI_PORTSC_PRC |
                               ((sc & XHCI_PORTSC_PEC) ? XHCI_PORTSC_PEC : 0U) |
                               ((sc & XHCI_PORTSC_CSC) ? XHCI_PORTSC_CSC : 0U);
                xhci_op_w32(XHCI_OP_PORTSC(pidx), ack);

                /* Let the link settle before reading back the final
                 * PORTSC speed field. Tegra234 post-reset speed bits
                 * occasionally lag PRC by a few ms. */
                uint64_t settle_start = timer_get_count();
                uint64_t settle_ticks = timer_get_frequency() / 100;  /* 10 ms */
                while (timer_get_count() - settle_start < settle_ticks) { }
                uint32_t final_sc = xhci_op_r32(XHCI_OP_PORTSC(pidx));
                if (!(final_sc & XHCI_PORTSC_PED)) {
                    /*
                     * On the former kexec path (#1252) the first read
                     * after PRC frequently landed in PED=0 / PLS=7. Give
                     * the link a little longer to settle before declaring
                     * the reset incomplete.
                     */
                    uint64_t extra_start = timer_get_count();
                    uint64_t extra_ticks = timer_get_frequency() / 5; /* 200 ms */
                    while (timer_get_count() - extra_start < extra_ticks) {
                        uint32_t retry_sc = xhci_op_r32(XHCI_OP_PORTSC(pidx));
                        uint32_t retry_pls =
                            (retry_sc & XHCI_PORTSC_PLS_MASK) >>
                            XHCI_PORTSC_PLS_SHIFT;
                        if ((retry_sc & XHCI_PORTSC_PED) || retry_pls != 7U) {
                            INFO("xhci: PORTSC[%u] post-reset settle (0x%08x -> 0x%08x)",
                                 pidx, (unsigned)final_sc, (unsigned)retry_sc);
                            final_sc = retry_sc;
                            break;
                        }
                    }
                }
                INFO("xhci: PORTSC[%u] reset complete (attempt %u, portsc=0x%08x -> 0x%08x)",
                     pidx, attempt, (unsigned)sc, (unsigned)final_sc);
                if (final_sc & XHCI_PORTSC_PED) {
                    xhci_active_portsc = final_sc;
                    return 0;
                }

                xhci_tegra_restore_context("post-reset ped=0");

                uint64_t restore_start = timer_get_count();
                uint64_t restore_ticks = timer_get_frequency() / 100;  /* 10 ms */
                while (timer_get_count() - restore_start < restore_ticks) { }

                uint32_t restored_sc = xhci_op_r32(XHCI_OP_PORTSC(pidx));
                INFO("xhci: PORTSC[%u] after Tegra context restore 0x%08x -> 0x%08x",
                     pidx, (unsigned)final_sc, (unsigned)restored_sc);
                if (restored_sc & XHCI_PORTSC_PED) {
                    xhci_active_portsc = restored_sc;
                    return 0;
                }

                WARN("xhci: PORTSC[%u] reset left PED=0 (0x%08x)%s",
                     pidx, (unsigned)restored_sc,
                     attempt < 3 ? " — retrying" : "");
                break;
            }
            if (timer_get_count() - start >= ticks) {
                WARN("xhci: PORTSC[%u] reset timeout (attempt %u, portsc=0x%08x)",
                     pidx, attempt,
                     (unsigned)xhci_op_r32(XHCI_OP_PORTSC(pidx)));
                return -1;
            }
        }
    }
    return -1;
}

/* -------------------------------------------------------------------------- */
/* Context construction helpers (Step 5b + 7a)                                 */
/* -------------------------------------------------------------------------- */

/*
 * Map usb_speed to the Slot / PORTSC speed ID the HC expects. See
 * xHCI §4.3 Table 4-4; USB 2.0 values are 1/2/3 = full/low/high.
 */
static uint32_t xhci_speed_to_id(enum usb_speed s)
{
    switch (s) {
    case USB_SPEED_FULL:  return XHCI_PORTSC_SPEED_FULL;
    case USB_SPEED_LOW:   return XHCI_PORTSC_SPEED_LOW;
    case USB_SPEED_HIGH:  return XHCI_PORTSC_SPEED_HIGH;
    case USB_SPEED_SUPER: return XHCI_PORTSC_SPEED_SUPER;
    default:              return 0;
    }
}

/*
 * Per §4.3 + §6.2.1.1: bMaxPacketSize0 depends on speed:
 *   low   -> 8
 *   full  -> 8, 16, 32, or 64. Linux/xHCI seeds EP0 with 64 here so the
 *                              first 8-byte device-descriptor probe uses
 *                              the controller's normal FS default-pipe
 *                              programming rather than an undersized MPS.
 *   high  -> 64
 *   super -> 512 (out of scope; accept for forward compatibility)
 */
static uint16_t xhci_ep0_max_packet(enum usb_speed s)
{
    switch (s) {
    case USB_SPEED_LOW:   return 8;
    case USB_SPEED_FULL:  return 64;
    case USB_SPEED_HIGH:  return 64;
    case USB_SPEED_SUPER: return 512;
    default:              return 8;
    }
}

static void xhci_try_power_cycle_port(uint8_t pidx, const char *why)
{
    if (!XHCI_HCC1_PPC(xhci_caps_cached.hcc_params1)) {
        return;
    }

    uint32_t portsc = xhci_op_r32(XHCI_OP_PORTSC(pidx));
    if ((portsc & XHCI_PORTSC_PP) == 0) {
        INFO("xhci: PORTSC[%u] power-cycle skipped (%s, pp=0, portsc=0x%08x)",
             (unsigned)pidx, why ? why : "probe", (unsigned)portsc);
        return;
    }

    uint32_t off = xhci_port_state_to_neutral(portsc) & ~XHCI_PORTSC_PP;
    xhci_op_w32(XHCI_OP_PORTSC(pidx), off);
    uint64_t start = timer_get_count();
    uint64_t ticks = timer_get_frequency() / 20; /* 50 ms */
    while (timer_get_count() - start < ticks) { }
    uint32_t after_off = xhci_op_r32(XHCI_OP_PORTSC(pidx));

    uint32_t on = xhci_port_state_to_neutral(after_off) | XHCI_PORTSC_PP;
    xhci_op_w32(XHCI_OP_PORTSC(pidx), on);
    start = timer_get_count();
    while (timer_get_count() - start < ticks) { }
    uint32_t after_on = xhci_op_r32(XHCI_OP_PORTSC(pidx));

    INFO("xhci: PORTSC[%u] power-cycle (%s) 0x%08x -> off 0x%08x -> on 0x%08x",
         (unsigned)pidx, why ? why : "probe",
         (unsigned)portsc, (unsigned)after_off, (unsigned)after_on);
}

/*
 * Populate an Input Context for ADDRESS_DEVICE on a freshly-opened
 * slot. Writes:
 *   - Input Control Ctx: Add = A0 | A1 (Slot + EP0)
 *   - Slot Ctx  DW0: Route = 0, Speed, Context Entries = 1 (EP0 only)
 *   - Slot Ctx  DW1: Root Hub Port Number
 *   - EP0 Ctx   DW0: Interval = 0 (control)
 *   - EP0 Ctx   DW1: CErr = 3, EP Type = CONTROL, Max Packet Size
 *   - EP0 Ctx   DW2: TR Dequeue Pointer (low) | DCS=1
 *   - EP0 Ctx   DW3: TR Dequeue Pointer (high)
 *   - EP0 Ctx   DW4: Average TRB Length = 0
 *
 * Linux leaves EP0's Average TRB Length at 0 for the healthy Realtek
 * hub path on nano-2. Keep that match here instead of carrying the
 * earlier "8-byte control setup" heuristic into the context.
 */
static void xhci_build_input_ctx_for_address(struct xhci_device *d,
                                             const struct usb_device *dev,
                                             uintptr_t ep0_ring_phys)
{
    bool cz = xhci_caps_cached.ctx_64;
    memset(d->input_ctx, 0, xhci_ctx_in_bytes(cz));

    /* Input Control Context — Add Slot + EP0 DCI=1 context. */
    uint32_t *in_add = xhci_in_control_dw(d->input_ctx, 1);
    *in_add = XHCI_INPUT_ADD_SLOT | XHCI_INPUT_ADD_EP(XHCI_DCI_EP0);

    /* Slot Context. */
    uint32_t *s0 = xhci_in_slot_dw(d->input_ctx, 0, cz);
    uint32_t *s1 = xhci_in_slot_dw(d->input_ctx, 1, cz);
    uint32_t speed_id = xhci_speed_to_id(dev->speed);
    /* Context Entries = 1 (only EP0 is valid until endpoint_configure
     * adds more). Route string comes from usb_core; root devices keep
     * it at 0, one-tier hub children use the downstream port number in
     * the low nibble. */
    *s0 = (dev->route_string & XHCI_SLOT_DW0_ROUTE_MASK) |
          (speed_id << XHCI_SLOT_DW0_SPEED_SHIFT) |
          (1U       << XHCI_SLOT_DW0_CTXENT_SHIFT);
    /* Root Hub Port Number is 1-based per spec. */
    *s1 = ((uint32_t)d->root_port << XHCI_SLOT_DW1_ROOT_PORT_SHIFT);
    /* EP0 Context. */
    uint32_t *e0 = xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 0, cz);
    uint32_t *e1 = xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 1, cz);
    uint32_t *e2 = xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 2, cz);
    uint32_t *e3 = xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 3, cz);
    uint32_t *e4 = xhci_in_ep_dw(d->input_ctx, XHCI_DCI_EP0, 4, cz);

    uint16_t mps = xhci_ep0_max_packet(dev->speed);
    *e0 = 0;                                  /* state=Disabled, interval=0 */
    *e1 = (3U  << XHCI_EP_DW1_CERR_SHIFT) |   /* CErr = 3 retries */
          (XHCI_EP_TYPE_CONTROL << XHCI_EP_DW1_EPTYPE_SHIFT) |
          ((uint32_t)mps << XHCI_EP_DW1_MAXPKT_SHIFT);
    *e2 = (uint32_t)(ep0_ring_phys & 0xFFFFFFFFu) | 0x1U;  /* DCS = 1 */
    *e3 = (uint32_t)(ep0_ring_phys >> 32);
    *e4 = 0U;

    INFO("xhci: address ctx route=0x%x speed_id=%u root_port=%u "
         "slot_dw0=0x%08x slot_dw1=0x%08x ep0_dw0=0x%08x ep0_dw1=0x%08x "
         "ep0_dw2=0x%08x ep0_dw3=0x%08x ep0_dw4=0x%08x",
         (unsigned)dev->route_string,
         (unsigned)speed_id,
         (unsigned)d->root_port,
         (unsigned)*s0, (unsigned)*s1,
         (unsigned)*e0, (unsigned)*e1, (unsigned)*e2,
         (unsigned)*e3, (unsigned)*e4);
}

/* -------------------------------------------------------------------------- */
/* device_open (Step 5b)                                                       */
/* -------------------------------------------------------------------------- */

int xhci_hcd_device_open(struct usb_device *dev)
{
    if (!xhci_live) return -1;
    if (dev == NULL) return -1;

    struct xhci_device *d = xhci_dev_pool_alloc();
    if (d == NULL) {
        WARN("xhci: device pool exhausted");
        return -1;
    }

    bool cz = xhci_caps_cached.ctx_64;

    /*
     * Allocate Device Context + Input Context. Both must be
     * 64-byte-aligned per xHCI §6.2.{1,5} table footnotes; we use the
     * full context stride (32 or 64) as the alignment.
     *
     * ncmem is a bump allocator with no free (see kernel/include/ncmem.h):
     * if any step of device_open fails, the NC bytes are stranded for
     * the life of the boot. Phase 3A runs device_open exactly once per
     * boot (single device, triggered either at init or via the #309
     * re-plug path), and a failure here is a boot-level problem that
     * warrants a reboot — so the stranded bytes are acceptable. The
     * same applies to the ep0 transfer ring allocated a few lines down.
     */
    d->dev_ctx = ncmem_alloc(xhci_ctx_dev_bytes(cz), 64);
    d->input_ctx = ncmem_alloc(xhci_ctx_in_bytes(cz), 64);
    if (d->dev_ctx == NULL || d->input_ctx == NULL) {
        WARN("xhci: NC alloc failed for device / input ctx");
        goto err;
    }
    memset(d->dev_ctx,   0, xhci_ctx_dev_bytes(cz));
    memset(d->input_ctx, 0, xhci_ctx_in_bytes(cz));
    d->dev_ctx_phys   = (uintptr_t)d->dev_ctx;
    d->input_ctx_phys = (uintptr_t)d->input_ctx;

    /* Allocate the EP0 transfer ring. */
    struct xhci_ring *ep0 = xhci_ring_pool_alloc();
    if (ep0 == NULL) {
        WARN("xhci: transfer-ring pool exhausted");
        goto err;
    }
    if (xhci_ring_alloc(ep0, 64) != 0) {
        xhci_ring_pool_free(ep0);
        goto err;
    }
    d->ep_rings[XHCI_DCI_EP0] = ep0;

    /* Root Hub Port Number for the Slot Context is 1-based (xHCI
     * §6.2.2). usb_core addresses ports as 0-based; the scan above
     * remembered which real PORTSC index actually has our USB 2
     * device, and that's the PORTSC we need to program here. */
    if (xhci_active_port == 0xFF) {
        WARN("xhci: device_open before port scan located a USB 2 port");
        goto err;
    }
    if (dev->root_hub_port != 0) {
        d->root_port = dev->root_hub_port;
    } else {
        d->root_port = (uint8_t)(xhci_active_port + 1U);
        dev->root_hub_port = d->root_port;
    }

    /*
     * On the former kexec path (#1252), after a Linux authorized=0,
     * Tegra sometimes inherited the USB2 root port still enabled but
     * sitting in U3 (0x00000e63). Normalize a suspended port here as
     * well, so the first default-address EP0 transfer doesn't depend
     * on the earlier reset policy branch.
     */
    xhci_active_portsc = xhci_resume_usb2_port_to_u0(xhci_active_port,
                                                     xhci_active_portsc,
                                                     "device_open pre-ep0");

    if (xhci_fullspeed_power_cycle_once &&
        dev->route_string == 0 &&
        dev->speed == USB_SPEED_FULL &&
        !(xhci_active_portsc & XHCI_PORTSC_PED)) {
        xhci_fullspeed_power_cycle_once = false;
        tegra_xusb_utmi_pad_power_cycle_active_lane("full-speed pre-open");
        xhci_active_portsc = xhci_op_r32(XHCI_OP_PORTSC(xhci_active_port));
        xhci_active_portsc = xhci_ack_port_changes(xhci_active_port,
                                                   xhci_active_portsc,
                                                   "full-speed utmi power-cycle");
        xhci_active_portsc = xhci_resume_usb2_port_to_u0(xhci_active_port,
                                                         xhci_active_portsc,
                                                         "full-speed utmi power-cycle");
        uint64_t settle_start = timer_get_count();
        uint64_t settle_ticks = timer_get_frequency() / 2; /* 500 ms */
        while (timer_get_count() - settle_start < settle_ticks) {
            uint32_t sc = xhci_op_r32(XHCI_OP_PORTSC(xhci_active_port));
            if (sc != xhci_active_portsc) {
                INFO("xhci: full-speed utmi power-cycle settle PORTSC[%u] 0x%08x -> 0x%08x",
                     (unsigned)xhci_active_port,
                     (unsigned)xhci_active_portsc,
                     (unsigned)sc);
                xhci_active_portsc = sc;
            }
        }
        INFO("xhci: post power-cycle PORTSC[%u]=0x%08x",
             (unsigned)xhci_active_port,
             (unsigned)xhci_active_portsc);
    }

    /*
     * Decide which speed to program into the Slot Context.
     *
     * On Tegra234 (measured on the former kexec path, #1252), the
     * speed field in PORTSC right after the reset often read as FULL
     * even when the device was running at HIGH — the chirp hasn't settled
     * and the value is effectively stale. If the pre-reset scan
     * observed HIGH, prefer that over the immediately-post-reset
     * value: the device was HIGH before, and a successful bus reset
     * should bring it back to HIGH (or it was physically disconnected
     * and we'd fail elsewhere). Control transfers at the wrong
     * signalling speed produce cc=4 (USB transaction error), which
     * is what we saw when trusting the stale FULL.
     *
     * If the pre-reset scan saw FULL / LOW the downgrade path is
     * trusted — we never observed those speeds renegotiate upward.
     */
    if (dev->route_string == 0) {
        bool connected_post = false;
        enum usb_speed speed_post = USB_SPEED_UNKNOWN;
        (void)xhci_decode_portsc(xhci_active_portsc,
                                  &connected_post, &speed_post);
        if (xhci_prereset_speed == USB_SPEED_HIGH &&
            speed_post != USB_SPEED_HIGH) {
            INFO("xhci: pre-reset HIGH but PORTSC reads %d post-reset; "
                 "using HIGH (stale PORTSC on Tegra)", (int)speed_post);
            dev->speed = USB_SPEED_HIGH;
        } else if (speed_post != USB_SPEED_UNKNOWN &&
                   speed_post != dev->speed) {
            INFO("xhci: post-reset speed %d (was %d on pre-reset scan)",
                 (int)speed_post, (int)dev->speed);
            dev->speed = speed_post;
        }
    }

    /* 1. ENABLE_SLOT. */
    struct xhci_trb cmd = {0};
    cmd.control = XHCI_TRB_TYPE(XHCI_TRB_CMD_ENABLE_SLOT);
    uint8_t cc = 0;
    uint8_t slot = 0;
    if (xhci_cmd_submit_and_wait(&cmd, &cc, &slot, 1000) != 0 ||
        cc != XHCI_CC_SUCCESS || slot == 0) {
        WARN("xhci: ENABLE_SLOT cc=%u slot=%u", cc, slot);
        goto err;
    }
    d->slot_id = slot;
    INFO("xhci: slot %u enabled for port %u", slot, d->root_port);

    /* 2. Build Input Context for ADDRESS_DEVICE and write DCBAA[slot]. */
    xhci_build_input_ctx_for_address(d, dev, ep0->phys);
    xhci_dcbaa[slot] = (uint64_t)d->dev_ctx_phys;
    dsb(sy);

    /*
     * 3. ADDRESS_DEVICE with BSR=0 (xHCI §4.3.4, §4.6.5). SLM-OS
     * powered the controller up from cold (#1084), so every device on
     * the bus is freshly reset and in the Default state. With BSR=0 the
     * controller assigns the USB address and sends SET_ADDRESS itself.
     * The assigned address is read back from the output Slot Context
     * and handed to usb_core with the device in the Address state, so
     * usb_core does not send its own SET_ADDRESS control transfer (an
     * xHC must never see one).
     *
     * A BSR=1 path, with retained-address probes, existed for devices
     * Linux had enumerated before a kexec; it was removed with Jetson
     * kexec boot (#1252).
     */
    memset(&cmd, 0, sizeof(cmd));
    cmd.param_lo = (uint32_t)(d->input_ctx_phys & 0xFFFFFFFFu);
    cmd.param_hi = (uint32_t)(d->input_ctx_phys >> 32);
    cmd.control  = XHCI_TRB_TYPE(XHCI_TRB_CMD_ADDRESS_DEVICE) |
                   ((uint32_t)slot << XHCI_TRB_SLOT_SHIFT);
    if (xhci_cmd_submit_and_wait(&cmd, &cc, NULL, 1000) != 0 ||
        cc != XHCI_CC_SUCCESS) {
        WARN("xhci: ADDRESS_DEVICE(BSR=0) cc=%u", cc);
        goto err_slot;
    }
    uint32_t dw3 = *xhci_dev_slot_dw(d->dev_ctx, 3);
    dev->address = (uint8_t)(dw3 & XHCI_SLOT_DW3_ADDR_MASK);
    dev->state = USB_STATE_ADDRESS;
    INFO("xhci: slot %u addressed (speed=%u, port=%u, BSR=0, address %u)",
         slot, (unsigned)dev->speed, d->root_port, (unsigned)dev->address);
    xhci_log_devctx_snapshot(d, "post-address");
    dev->hcd_private = d;
    return 0;

err_slot: {
        /* Best effort: DISABLE_SLOT so we don't leak the slot. */
        struct xhci_trb dis = {0};
        uint8_t cc_dis = 0;
        dis.control = XHCI_TRB_TYPE(XHCI_TRB_CMD_DISABLE_SLOT) |
                      ((uint32_t)slot << XHCI_TRB_SLOT_SHIFT);
        (void)xhci_cmd_submit_and_wait(&dis, &cc_dis, NULL, 500);
        INFO("xhci: DISABLE_SLOT(slot=%u, err_slot) cc=%u",
             (unsigned)slot, (unsigned)cc_dis);
        xhci_dcbaa[slot] = 0;
    }
err:
    xhci_dev_pool_free(d);
    return -1;
}

/* -------------------------------------------------------------------------- */
/* device_close                                                                */
/* -------------------------------------------------------------------------- */

void xhci_hcd_device_close(struct usb_device *dev)
{
    if (!xhci_live || dev == NULL) {
        return;
    }
    struct xhci_device *d = (struct xhci_device *)dev->hcd_private;
    if (d == NULL) {
        return;
    }

    if (d->slot_id != 0) {
        struct xhci_trb cmd = {0};
        uint8_t cc = 0;
        cmd.control = XHCI_TRB_TYPE(XHCI_TRB_CMD_DISABLE_SLOT) |
                      ((uint32_t)d->slot_id << XHCI_TRB_SLOT_SHIFT);
        (void)xhci_cmd_submit_and_wait(&cmd, &cc, NULL, 500);
        INFO("xhci: DISABLE_SLOT(slot=%u, device_close) cc=%u",
             (unsigned)d->slot_id, (unsigned)cc);
        xhci_dcbaa[d->slot_id] = 0;
        d->slot_id = 0;
    }

    dev->hcd_private = NULL;
    xhci_dev_pool_free(d);
}

/* -------------------------------------------------------------------------- */
/* endpoint_configure (Step 7a)                                                */
/* -------------------------------------------------------------------------- */

static uint32_t xhci_ep_type_from_usb(uint8_t attributes, uint8_t address)
{
    uint8_t xfer = attributes & USB_XFER_TYPE_MASK;
    bool in = (address & USB_DIR_IN) != 0;
    switch (xfer) {
    case USB_XFER_CONTROL:   return XHCI_EP_TYPE_CONTROL;
    case USB_XFER_BULK:      return in ? XHCI_EP_TYPE_BULK_IN  : XHCI_EP_TYPE_BULK_OUT;
    case USB_XFER_INTERRUPT: return in ? XHCI_EP_TYPE_INT_IN   : XHCI_EP_TYPE_INT_OUT;
    case USB_XFER_ISOC:      return in ? XHCI_EP_TYPE_ISOC_IN  : XHCI_EP_TYPE_ISOC_OUT;
    default:                 return XHCI_EP_TYPE_CONTROL;
    }
}

static uint32_t xhci_interval_ceil_log2(uint32_t period)
{
    uint32_t shift = 0;
    uint32_t value = 1;

    while (value < period && shift < 0xFF) {
        value <<= 1;
        shift++;
    }
    return shift;
}

static uint32_t xhci_ep_interval_from_usb(const struct usb_device *dev,
                                          const struct usb_endpoint *ep)
{
    uint8_t xfer = ep->attributes & USB_XFER_TYPE_MASK;
    uint32_t interval = ep->interval;

    if (interval == 0) {
        return 0;
    }

    if (xfer == USB_XFER_CONTROL || xfer == USB_XFER_BULK) {
        return 0;
    }

    /*
     * xHCI stores the endpoint interval in 125 us quanta. For FS/LS
     * interrupt endpoints the USB descriptor expresses bInterval in
     * frames, so convert it to microframes and round up to the next
     * power of two the same way Linux does.
     */
    if ((dev->speed == USB_SPEED_FULL || dev->speed == USB_SPEED_LOW) &&
        xfer == USB_XFER_INTERRUPT) {
        return xhci_interval_ceil_log2(interval * 8U);
    }

    /*
     * HS interrupt and HS/FS isochronous descriptors already encode
     * the polling period as an exponent, and xHCI wants that exponent
     * minus one.
     */
    return interval - 1U;
}

static uint32_t xhci_ep_dw4_from_usb(const struct usb_endpoint *ep)
{
    uint8_t xfer = ep->attributes & USB_XFER_TYPE_MASK;

    switch (xfer) {
    case USB_XFER_CONTROL:
    case USB_XFER_BULK:
        /*
         * Linux leaves Avg TRB Length / Max ESIT Payload at 0 for the
         * healthy USB2 control and bulk contexts on nano-2.
         */
        return 0;

    case USB_XFER_INTERRUPT:
    case USB_XFER_ISOC: {
        uint32_t payload = ep->max_packet;
        return (payload & XHCI_EP_DW4_AVG_TRB_LEN_MASK) |
               ((payload << XHCI_EP_DW4_MAX_ESIT_SHIFT) &
                XHCI_EP_DW4_MAX_ESIT_MASK);
    }

    default:
        return 0;
    }
}

int xhci_hcd_endpoint_configure(struct usb_device *dev,
                                const struct usb_endpoint *ep)
{
    if (!xhci_live || dev == NULL || ep == NULL || !ep->valid) {
        return -1;
    }
    struct xhci_device *d = (struct xhci_device *)dev->hcd_private;
    if (d == NULL) {
        return -1;
    }

    bool cz = xhci_caps_cached.ctx_64;
    unsigned dci = xhci_dci_ep(ep->address);
    if (dci < 2 || dci > 31) {
        return -1;
    }
    if (d->ep_rings[dci] != NULL) {
        INFO("xhci: ep 0x%02x already configured (dci=%u)",
             ep->address, dci);
        return 0;
    }

    const struct usb_endpoint *cfg_eps[USB_MAX_ENDPOINTS_PER_DEV] = {0};
    struct xhci_ring *cfg_rings[USB_MAX_ENDPOINTS_PER_DEV] = {0};
    unsigned cfg_dcis[USB_MAX_ENDPOINTS_PER_DEV] = {0};
    unsigned cfg_count = 0;
    unsigned max_dci = dci;
    bool batch_all = false;

    bool any_non_ep0_configured = false;
    unsigned valid_non_ep0 = 0;
    for (unsigned i = 0; i < USB_MAX_ENDPOINTS_PER_DEV; i++) {
        if (!dev->endpoints[i].valid) {
            continue;
        }
        unsigned ep_dci = xhci_dci_ep(dev->endpoints[i].address);
        if (ep_dci < 2 || ep_dci > 31) {
            continue;
        }
        valid_non_ep0++;
        if (d->ep_rings[ep_dci] != NULL) {
            any_non_ep0_configured = true;
        }
    }
    batch_all = !any_non_ep0_configured && valid_non_ep0 > 1;

    if (batch_all) {
        for (unsigned i = 0; i < USB_MAX_ENDPOINTS_PER_DEV; i++) {
            const struct usb_endpoint *cfg_ep = &dev->endpoints[i];
            if (!cfg_ep->valid) {
                continue;
            }

            unsigned cfg_dci_i = xhci_dci_ep(cfg_ep->address);
            if (cfg_dci_i < 2 || cfg_dci_i > 31) {
                continue;
            }

            struct xhci_ring *cfg_ring = xhci_ring_pool_alloc();
            if (cfg_ring == NULL) {
                WARN("xhci: out of transfer rings for batched endpoint 0x%02x",
                     cfg_ep->address);
                goto err_free_cfg_rings;
            }
            if (xhci_ring_alloc(cfg_ring, 64) != 0) {
                xhci_ring_pool_free(cfg_ring);
                goto err_free_cfg_rings;
            }

            cfg_eps[cfg_count] = cfg_ep;
            cfg_rings[cfg_count] = cfg_ring;
            cfg_dcis[cfg_count] = cfg_dci_i;
            if (cfg_dci_i > max_dci) {
                max_dci = cfg_dci_i;
            }
            cfg_count++;
        }

        INFO("xhci: batching CONFIGURE_ENDPOINT slot=%u endpoints=%u max_dci=%u first_ep=0x%02x",
             (unsigned)d->slot_id,
             (unsigned)cfg_count,
             (unsigned)max_dci,
             (unsigned)ep->address);
    } else {
        struct xhci_ring *cfg_ring = xhci_ring_pool_alloc();
        if (cfg_ring == NULL) {
            WARN("xhci: out of transfer rings for ep 0x%02x", ep->address);
            return -1;
        }
        if (xhci_ring_alloc(cfg_ring, 64) != 0) {
            xhci_ring_pool_free(cfg_ring);
            return -1;
        }
        cfg_eps[0] = ep;
        cfg_rings[0] = cfg_ring;
        cfg_dcis[0] = dci;
        cfg_count = 1;
    }

    /* Input Context: Add bit for this DCI, keep Slot Context, rewrite
     * EP context for this DCI. Zero the Drop flags (no de-configure). */
    memset(d->input_ctx, 0, xhci_ctx_in_bytes(cz));
    uint32_t *in_add  = xhci_in_control_dw(d->input_ctx, 1);
    *in_add = XHCI_INPUT_ADD_SLOT;
    for (unsigned i = 0; i < cfg_count; i++) {
        *in_add |= XHCI_INPUT_ADD_EP(cfg_dcis[i]);
    }

    /* Update Slot Context: start from the live slot image so retained
     * addr/state survive, then bump Context Entries to cover the new EP. */
    uint32_t *s0 = xhci_in_slot_dw(d->input_ctx, 0, cz);
    uint32_t *s1 = xhci_in_slot_dw(d->input_ctx, 1, cz);
    uint32_t *s2 = xhci_in_slot_dw(d->input_ctx, 2, cz);
    uint32_t *s3 = xhci_in_slot_dw(d->input_ctx, 3, cz);
    if (d->dev_ctx != NULL) {
        *s0 = *xhci_dev_slot_dw(d->dev_ctx, 0);
        *s1 = *xhci_dev_slot_dw(d->dev_ctx, 1);
        *s2 = *xhci_dev_slot_dw(d->dev_ctx, 2);
        *s3 = *xhci_dev_slot_dw(d->dev_ctx, 3);
    } else {
        uint32_t speed_id = xhci_speed_to_id(dev->speed);
        *s0 = (dev->route_string & XHCI_SLOT_DW0_ROUTE_MASK) |
              (speed_id << XHCI_SLOT_DW0_SPEED_SHIFT);
        *s1 = ((uint32_t)d->root_port << XHCI_SLOT_DW1_ROOT_PORT_SHIFT);
        *s2 = 0;
        *s3 = 0;
    }
    *s0 = (*s0 & ~XHCI_SLOT_DW0_CTXENT_MASK) |
          ((uint32_t)max_dci << XHCI_SLOT_DW0_CTXENT_SHIFT);
    if (dev->state >= USB_STATE_ADDRESS && dev->address != 0) {
        uint32_t slot_state = 2U;
        uint32_t old_addr = *s3 & XHCI_SLOT_DW3_ADDR_MASK;
        uint32_t old_state = (*s3 & XHCI_SLOT_DW3_STATE_MASK) >>
                             XHCI_SLOT_DW3_STATE_SHIFT;
        if (old_addr != dev->address || old_state != slot_state) {
            INFO("xhci: patching fresh slot %u configure ctx addr/state "
                 "(addr %u->%u state %u->%u ep=0x%02x)",
                 (unsigned)d->slot_id,
                 (unsigned)old_addr,
                 (unsigned)dev->address,
                 (unsigned)old_state,
                 (unsigned)slot_state,
                 (unsigned)ep->address);
        }
        *s3 = (*s3 & ~XHCI_SLOT_DW3_ADDR_MASK) |
              ((uint32_t)dev->address & XHCI_SLOT_DW3_ADDR_MASK);
        *s3 = (*s3 & ~XHCI_SLOT_DW3_STATE_MASK) |
              (slot_state << XHCI_SLOT_DW3_STATE_SHIFT);
        if (d->dev_ctx != NULL) {
            uint32_t *live_s3 = xhci_dev_slot_dw(d->dev_ctx, 3);
            *live_s3 = (*live_s3 & ~XHCI_SLOT_DW3_ADDR_MASK) |
                       ((uint32_t)dev->address & XHCI_SLOT_DW3_ADDR_MASK);
            *live_s3 = (*live_s3 & ~XHCI_SLOT_DW3_STATE_MASK) |
                       (slot_state << XHCI_SLOT_DW3_STATE_SHIFT);
        }
    }

    for (unsigned i = 0; i < cfg_count; i++) {
        const struct usb_endpoint *cfg_ep = cfg_eps[i];
        struct xhci_ring *cfg_ring = cfg_rings[i];
        unsigned cfg_dci_i = cfg_dcis[i];
        uint32_t ep_type = xhci_ep_type_from_usb(cfg_ep->attributes, cfg_ep->address);
        uint32_t interval = xhci_ep_interval_from_usb(dev, cfg_ep);
        uint32_t *e0 = xhci_in_ep_dw(d->input_ctx, cfg_dci_i, 0, cz);
        uint32_t *e1 = xhci_in_ep_dw(d->input_ctx, cfg_dci_i, 1, cz);
        uint32_t *e2 = xhci_in_ep_dw(d->input_ctx, cfg_dci_i, 2, cz);
        uint32_t *e3 = xhci_in_ep_dw(d->input_ctx, cfg_dci_i, 3, cz);
        uint32_t *e4 = xhci_in_ep_dw(d->input_ctx, cfg_dci_i, 4, cz);
        uint32_t dw4 = xhci_ep_dw4_from_usb(cfg_ep);

        *e0 = (interval << XHCI_EP_DW0_INTERVAL_SHIFT) & XHCI_EP_DW0_INTERVAL_MASK;
        *e1 = (3U << XHCI_EP_DW1_CERR_SHIFT) |
              (ep_type << XHCI_EP_DW1_EPTYPE_SHIFT) |
              ((uint32_t)cfg_ep->max_packet << XHCI_EP_DW1_MAXPKT_SHIFT);
        *e2 = (uint32_t)(cfg_ring->phys & 0xFFFFFFFFu) | 0x1U;
        *e3 = (uint32_t)(cfg_ring->phys >> 32);
        *e4 = dw4;
        INFO("xhci: configure ep 0x%02x slot=%u dci=%u speed=%u raw_interval=%u encoded_interval=%u "
             "ep_dw0=0x%08x ep_dw1=0x%08x ep_dw2=0x%08x ep_dw3=0x%08x ep_dw4=0x%08x",
             (unsigned)cfg_ep->address,
             (unsigned)d->slot_id,
             (unsigned)cfg_dci_i,
             (unsigned)dev->speed,
             (unsigned)cfg_ep->interval,
             (unsigned)interval,
             (unsigned)*e0, (unsigned)*e1, (unsigned)*e2,
             (unsigned)*e3, (unsigned)*e4);
    }
    dsb(sy);

    /* CONFIGURE_ENDPOINT. */
    struct xhci_trb cmd = {0};
    cmd.param_lo = (uint32_t)(d->input_ctx_phys & 0xFFFFFFFFu);
    cmd.param_hi = (uint32_t)(d->input_ctx_phys >> 32);
    cmd.control  = XHCI_TRB_TYPE(XHCI_TRB_CMD_CONFIGURE_EP) |
                   ((uint32_t)d->slot_id << XHCI_TRB_SLOT_SHIFT);
    uint8_t cc = 0;
    if (xhci_cmd_submit_and_wait(&cmd, &cc, NULL, 1000) != 0 ||
        cc != XHCI_CC_SUCCESS) {
        WARN("xhci: CONFIGURE_ENDPOINT ep 0x%02x cc=%u", ep->address, cc);
        goto err_free_cfg_rings;
    }

    for (unsigned i = 0; i < cfg_count; i++) {
        d->ep_rings[cfg_dcis[i]] = cfg_rings[i];
        INFO("xhci: ep 0x%02x configured (dci=%u, type=%u, mps=%u)",
             cfg_eps[i]->address,
             cfg_dcis[i],
             xhci_ep_type_from_usb(cfg_eps[i]->attributes, cfg_eps[i]->address),
             cfg_eps[i]->max_packet);
    }
    return 0;

err_free_cfg_rings:
    for (unsigned i = 0; i < cfg_count; i++) {
        if (cfg_rings[i] != NULL) {
            xhci_ring_pool_free(cfg_rings[i]);
        }
    }
    return -1;
}

#else  /* !PLATFORM_JETSON_ORIN_NANO */

/* Non-Jetson stubs so the driver compiles on every target. */
bool xhci_decode_portsc(uint32_t portsc, bool *c, enum usb_speed *s)
{
    /* Same pure logic on every platform — the register map is
     * identical across xHCI 1.2 controllers; only the MMIO base
     * changes. Tests link against this stub path on QEMU/x86/Pi5. */
    bool cc = (portsc & XHCI_PORTSC_CCS) != 0;
    uint32_t sp = (portsc & XHCI_PORTSC_SPEED_MASK) >> XHCI_PORTSC_SPEED_SHIFT;
    enum usb_speed spv = USB_SPEED_UNKNOWN;
    bool known = true;
    if (cc) {
        switch (sp) {
        case XHCI_PORTSC_SPEED_FULL:  spv = USB_SPEED_FULL;  break;
        case XHCI_PORTSC_SPEED_LOW:   spv = USB_SPEED_LOW;   break;
        case XHCI_PORTSC_SPEED_HIGH:  spv = USB_SPEED_HIGH;  break;
        case XHCI_PORTSC_SPEED_SUPER: spv = USB_SPEED_SUPER; break;
        default: spv = USB_SPEED_UNKNOWN; known = false;     break;
        }
    }
    if (c) *c = cc;
    if (s) *s = spv;
    return known;
}

bool xhci_hcd_port_status(uint8_t p, bool *c, enum usb_speed *s)
{
    (void)p; (void)c; (void)s; return false;
}
int  xhci_hcd_port_reset(uint8_t p)              { (void)p; return -1; }
int  xhci_hcd_device_open(struct usb_device *d)   { (void)d; return -1; }
void xhci_hcd_device_close(struct usb_device *d)  { (void)d; }
int  xhci_hcd_endpoint_configure(struct usb_device *d,
                                 const struct usb_endpoint *e)
{ (void)d; (void)e; return -1; }

#endif /* PLATFORM_JETSON_ORIN_NANO */
