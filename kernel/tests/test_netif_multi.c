/*
 * test_netif_multi.c - Several network interfaces (#25).
 *
 * eth0 (the board's wired NIC: virtio-net on QEMU) and usb0 (USB
 * CDC-ECM; a fake driver here) coexist: one netif per driver class,
 * hot attach of a driver registered after net_init, per-interface
 * carrier events and counters, the default-route policy (eth0 first
 * when it has carrier and a lease, else usb0) and source routing.
 *
 * Runs after test_net.c / test_net_link.c, which leave eth0 up with a
 * DHCP lease from QEMU's SLIRP server; lease-dependent tests are
 * ignored when it is not up. Every test restores eth0's driver and
 * removes usb0.
 */
#include "unity.h"
#include "test_harness.h"
#include "../include/net.h"
#include "../include/net_driver.h"
#include "arch/sys_arch.h"   /* sys_now() */
#include "lwip/netif.h"
#include "lwip/ip4_addr.h"
#include "lwip/opt.h"   /* IP_DEFAULT_TTL */
#include "lwip/pbuf.h"
#include "../include/task.h"    /* task_current (pump wake test) */
#include "../include/timer.h"   /* sleep_ms */
#include "../include/uart.h"    /* uart_printf */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

extern int net_route_pick(const int ranks[NET_IF_COUNT]);
extern int net_test_inject_rx_frame_if(int idx, const uint8_t *frame, size_t len);
extern struct netif *slm_ip4_route_src(const ip4_addr_t *src, const ip4_addr_t *dest);

/* ---- fake usb0 ---- */
static bool usb_carrier;
static int usb_inits;
static uint32_t usb_sent;

static int usb_init(void) { usb_inits++; return 0; }
static int usb_send(const void *buf, size_t len) { (void)buf; (void)len; usb_sent++; return 0; }
static int usb_recv(void *buf, size_t max) { (void)buf; (void)max; return 0; }
static void usb_get_mac(uint8_t mac[6])
{
    static const uint8_t m[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x99 };
    memcpy(mac, m, 6);
}
static bool usb_link(void) { return usb_carrier; }

static const struct net_driver fake_usb = {
    .name = "test-fake-usb",
    .init = usb_init,
    .send = usb_send,
    .recv = usb_recv,
    .get_mac = usb_get_mac,
    .link_status = usb_link,
    .iface = NET_IF_USB,
};

/* ---- eth0 wrapper with a controllable carrier ---- */
static const struct net_driver *eth_base;
static bool eth_carrier = true;

static int eth_init(void) { return 0; }
static int eth_send(const void *b, size_t l) { return eth_base->send(b, l); }
static int eth_recv(void *b, size_t m) { return eth_base->recv(b, m); }
static void eth_mac(uint8_t mac[6]) { eth_base->get_mac(mac); }
static bool eth_link(void) { return eth_carrier && eth_base->link_status(); }
static void eth_reap(void)
{
    if (eth_base->tx_reap) {
        eth_base->tx_reap();
    }
}

static const struct net_driver eth_wrap = {
    .name = "test-eth-wrap",
    .init = eth_init,
    .send = eth_send,
    .recv = eth_recv,
    .get_mac = eth_mac,
    .link_status = eth_link,
    .tx_reap = eth_reap,
};

static bool eth_ready(void)
{
    return net_is_up() && net_iface_attached(NET_IF_ETH) &&
           net_get_driver_class(NET_IF_ETH) != NULL;
}

static void poll_ms(uint32_t ms)
{
    uint32_t t0 = sys_now();
    while (sys_now() - t0 < ms) {
        net_poll();
    }
}

static void attach_usb(bool carrier)
{
    usb_carrier = carrier;
    net_register_driver(&fake_usb);
    net_poll();   /* hot attach happens on the next poll */
}

static void teardown(void)
{
    net_unregister_class(NET_IF_USB);
    if (eth_base != NULL && net_get_driver_class(NET_IF_ETH) == &eth_wrap) {
        net_register_driver(eth_base);
    }
    eth_carrier = true;
    net_poll();
}

/* ---- pure policy ---- */

static void test_route_pick_policy(void)
{
    int r[NET_IF_COUNT];
    /* nothing attached */
    r[0] = 0; r[1] = 0;
    TEST_ASSERT_EQUAL_INT(-1, net_route_pick(r));
    /* both leased: eth0 wins the tie */
    r[0] = 4; r[1] = 4;
    TEST_ASSERT_EQUAL_INT(NET_IF_ETH, net_route_pick(r));
    /* eth0 link down, usb0 leased */
    r[0] = 1; r[1] = 4;
    TEST_ASSERT_EQUAL_INT(NET_IF_USB, net_route_pick(r));
    /* eth0 only has its fallback address, usb0 a lease */
    r[0] = 3; r[1] = 4;
    TEST_ASSERT_EQUAL_INT(NET_IF_USB, net_route_pick(r));
    /* usb0 absent, eth0 without carrier: still eth0 */
    r[0] = 1; r[1] = 0;
    TEST_ASSERT_EQUAL_INT(NET_IF_ETH, net_route_pick(r));
    /* eth0 absent */
    r[0] = 0; r[1] = 2;
    TEST_ASSERT_EQUAL_INT(NET_IF_USB, net_route_pick(r));
}

static void test_names_and_lookup(void)
{
    TEST_ASSERT_EQUAL_STRING("eth0", net_iface_name(NET_IF_ETH));
    TEST_ASSERT_EQUAL_STRING("usb0", net_iface_name(NET_IF_USB));
    TEST_ASSERT_NULL(net_iface_name(2));
    TEST_ASSERT_NULL(net_iface_name(-1));
    TEST_ASSERT_EQUAL_INT(NET_IF_ETH, net_iface_lookup("eth0"));
    TEST_ASSERT_EQUAL_INT(NET_IF_USB, net_iface_lookup("usb0"));
    TEST_ASSERT_EQUAL_INT(-1, net_iface_lookup("sl0"));
    TEST_ASSERT_EQUAL_INT(-1, net_iface_lookup(NULL));
}

static void test_register_by_class(void)
{
    const struct net_driver *eth = net_get_driver_class(NET_IF_ETH);
    /* Whichever interface is primary now (eth0 on QEMU; on jetson-nano-2
     * the one holding the best address, often usb0) stays primary:
     * registering a driver by class does not move it. */
    int primary = net_primary_iface();
    net_register_driver(&fake_usb);
    const struct net_driver *usb_now = net_get_driver_class(NET_IF_USB);
    const struct net_driver *eth_now = net_get_driver_class(NET_IF_ETH);
    int primary_now = net_primary_iface();
    const struct net_driver *primary_drv = net_get_driver();
    /* Undo before asserting, so a failure here does not leave the fake
     * in the usb0 slot for the tests after it. */
    net_unregister_class(NET_IF_USB);

    TEST_ASSERT_EQUAL_PTR(&fake_usb, usb_now);
    TEST_ASSERT_EQUAL_PTR(eth, eth_now);
    TEST_ASSERT_EQUAL_INT(primary, primary_now);
    if (eth != NULL && primary == NET_IF_ETH) {
        TEST_ASSERT_EQUAL_PTR(eth, primary_drv);
    }
    TEST_ASSERT_NULL(net_get_driver_class(NET_IF_USB));
    TEST_ASSERT_EQUAL_PTR(eth, net_get_driver_class(NET_IF_ETH));
}

/* ---- live (eth0 up on QEMU) ---- */

static void test_hot_attach_usb0_beside_eth0(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    eth_base = net_get_driver_class(NET_IF_ETH);
    int inits = usb_inits;
    attach_usb(true);
    TEST_ASSERT_TRUE(net_iface_attached(NET_IF_USB));
    TEST_ASSERT_EQUAL_INT(inits + 1, usb_inits);
    /* A second poll does not re-init. */
    net_poll();
    TEST_ASSERT_EQUAL_INT(inits + 1, usb_inits);

    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(NET_IF_USB, &info));
    TEST_ASSERT_EQUAL_UINT8(0x99, info.mac[5]);
    TEST_ASSERT_TRUE(info.link_up);
    /* The second netif starts unconfigured (no shared fallback address)
     * and runs its own DHCP client. */
    TEST_ASSERT_EQUAL_UINT32(0, info.ip_addr);
    TEST_ASSERT_TRUE(info.dhcp_enabled);
    TEST_ASSERT_TRUE(usb_sent > 0);   /* DHCP DISCOVER went out on usb0 */

    /* eth0 keeps the default route; the primary interface is eth0. */
    TEST_ASSERT_EQUAL_INT(NET_IF_ETH, net_default_iface());
    TEST_ASSERT_EQUAL_INT(NET_IF_ETH, net_primary_iface());
    teardown();
    TEST_ASSERT_FALSE(net_iface_attached(NET_IF_USB));
}

static void test_default_route_follows_eth0_carrier(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    eth_base = net_get_driver_class(NET_IF_ETH);
    struct net_info e;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(NET_IF_ETH, &e));
    if (e.dhcp_status != NET_DHCP_BOUND) {
        /* An earlier suite may have left a static address: get a lease
         * from QEMU's SLIRP server (answers within milliseconds). */
        (void)net_enable_dhcp_if(NET_IF_ETH);
        uint32_t t0 = sys_now();
        while (sys_now() - t0 < 5000 &&
               (net_get_info_if(NET_IF_ETH, &e) != 0 || e.dhcp_status != NET_DHCP_BOUND)) {
            net_poll();
        }
    }
    if (e.dhcp_status != NET_DHCP_BOUND) {
        TEST_IGNORE_MESSAGE("eth0 has no DHCP lease");
    }
    attach_usb(true);
    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(NET_IF_USB,
                                                  net_ip4_addr(192, 168, 77, 2),
                                                  net_ip4_addr(255, 255, 255, 0),
                                                  net_ip4_addr(192, 168, 77, 1)));
    net_poll();
    TEST_ASSERT_EQUAL_INT(NET_IF_ETH, net_default_iface());   /* tie: eth0 */

    net_register_driver(&eth_wrap);
    eth_carrier = false;
    net_poll();
    TEST_ASSERT_EQUAL_INT(NET_IF_USB, net_default_iface());

    eth_carrier = true;
    /* eth0 re-confirms its lease (DHCP REBOOT) and takes the route back. */
    uint32_t t0 = sys_now();
    while (sys_now() - t0 < 3000 && net_default_iface() != NET_IF_ETH) {
        net_poll();
    }
    TEST_ASSERT_EQUAL_INT(NET_IF_ETH, net_default_iface());
    teardown();
}

static void test_source_routing(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    eth_base = net_get_driver_class(NET_IF_ETH);
    attach_usb(true);
    /* Same subnet as eth0 on purpose: the Jetson lab puts both adapters
     * on one LAN. */
    struct net_info e;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(NET_IF_ETH, &e));
    uint32_t usb_ip = (e.ip_addr & e.netmask) | (net_ip4_addr(0, 0, 0, 77) & ~e.netmask);
    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(NET_IF_USB, usb_ip, e.netmask, e.gateway));
    net_poll();

    ip4_addr_t src, dst, any;
    src.addr = usb_ip;
    dst.addr = e.gateway;
    ip4_addr_set_zero(&any);
    struct netif *n = slm_ip4_route_src(&src, &dst);
    TEST_ASSERT_NOT_NULL(n);
    TEST_ASSERT_EQUAL_INT('u', n->name[0]);   /* bound to usb0's address */
    src.addr = e.ip_addr;
    n = slm_ip4_route_src(&src, &dst);
    TEST_ASSERT_NOT_NULL(n);
    TEST_ASSERT_EQUAL_INT('e', n->name[0]);
    n = slm_ip4_route_src(&any, &dst);        /* unbound: default netif */
    TEST_ASSERT_NOT_NULL(n);
    TEST_ASSERT_EQUAL_INT('e', n->name[0]);
    TEST_ASSERT_NULL(slm_ip4_route_src(NULL, &dst));

    /* usb0 without carrier no longer claims its address's traffic. */
    usb_carrier = false;
    net_poll();
    src.addr = usb_ip;
    n = slm_ip4_route_src(&src, &dst);
    TEST_ASSERT_TRUE(n == NULL || n->name[0] == 'e');
    teardown();
}

static void test_link_events_and_counters_per_iface(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    eth_base = net_get_driver_class(NET_IF_ETH);
    attach_usb(true);
    struct net_link_stats e0, u0, e1, u1;
    TEST_ASSERT_EQUAL_INT(0, net_get_link_stats_if(NET_IF_ETH, &e0));
    TEST_ASSERT_EQUAL_INT(0, net_get_link_stats_if(NET_IF_USB, &u0));

    /* A bounce on usb0 between two polls is replayed on usb0 only. */
    usb_carrier = false;
    net_driver_link_event_from(&fake_usb, false);
    usb_carrier = true;
    net_driver_link_event_from(&fake_usb, true);
    net_poll();
    TEST_ASSERT_EQUAL_INT(0, net_get_link_stats_if(NET_IF_ETH, &e1));
    TEST_ASSERT_EQUAL_INT(0, net_get_link_stats_if(NET_IF_USB, &u1));
    TEST_ASSERT_EQUAL_UINT32(u0.driver_events + 2, u1.driver_events);
    TEST_ASSERT_EQUAL_UINT32(u0.bounces_replayed + 1, u1.bounces_replayed);
    TEST_ASSERT_EQUAL_UINT32(e0.driver_events, e1.driver_events);
    TEST_ASSERT_EQUAL_UINT32(e0.bounces_replayed, e1.bounces_replayed);

    /* RX counters are per interface; the aggregate counts both. */
    struct net_stats se0, su0, se1, su1, all0, all1;
    net_get_stats_if(NET_IF_ETH, &se0);
    net_get_stats_if(NET_IF_USB, &su0);
    net_get_stats(&all0);
    uint8_t frame[60];
    memset(frame, 0, sizeof(frame));
    memset(frame, 0xFF, 6);            /* broadcast */
    frame[12] = 0x88;                  /* unknown ethertype: dropped by lwIP */
    frame[13] = 0xB5;
    (void)net_test_inject_rx_frame_if(NET_IF_USB, frame, sizeof(frame));
    net_get_stats_if(NET_IF_ETH, &se1);
    net_get_stats_if(NET_IF_USB, &su1);
    net_get_stats(&all1);
    TEST_ASSERT_EQUAL_UINT64(su0.rx_packets + 1, su1.rx_packets);
    TEST_ASSERT_EQUAL_UINT64(se0.rx_packets, se1.rx_packets);
    TEST_ASSERT_TRUE(all1.rx_packets >= all0.rx_packets + 1);
    teardown();
}

static void test_detach_leaves_eth0_default(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    eth_base = net_get_driver_class(NET_IF_ETH);
    attach_usb(true);
    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(NET_IF_USB,
                                                  net_ip4_addr(192, 168, 78, 2),
                                                  net_ip4_addr(255, 255, 255, 0), 0));
    net_register_driver(&eth_wrap);
    eth_carrier = false;
    net_poll();
    TEST_ASSERT_EQUAL_INT(NET_IF_USB, net_default_iface());
    net_unregister_class(NET_IF_USB);
    TEST_ASSERT_FALSE(net_iface_attached(NET_IF_USB));
    TEST_ASSERT_EQUAL_INT(NET_E_NOT_INIT, net_get_info_if(NET_IF_USB, (struct net_info[1]){0}));
    /* eth0 without carrier is the only netif: it holds the route. */
    TEST_ASSERT_EQUAL_INT(NET_IF_ETH, net_default_iface());
    eth_carrier = true;
    poll_ms(50);
    teardown();
    TEST_ASSERT_TRUE(net_iface_attached(NET_IF_ETH));
}

/*
 * Attach runs a driver's init() exactly once even when a second
 * attacher (net_pump's net_poll racing the shell's net_init, as seen
 * on hardware) gets in while the first is still inside init(). The
 * fake init() re-enters the attach step to play the second caller.
 */
extern int net_test_attach_pending(void);
static int race_inits;
static int race_nested_attached;
static int race_init(void)
{
    race_inits++;
    race_nested_attached = net_test_attach_pending();
    return 0;
}

static const struct net_driver race_usb = {
    .name = "test-race-usb",
    .init = race_init,
    .send = usb_send,
    .recv = usb_recv,
    .get_mac = usb_get_mac,
    .link_status = usb_link,
    .iface = NET_IF_USB,
};

static void test_attach_inits_driver_once(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    eth_base = net_get_driver_class(NET_IF_ETH);
    race_inits = 0;
    race_nested_attached = -1;
    usb_carrier = false;
    net_register_driver(&race_usb);
    TEST_ASSERT_EQUAL_INT(1, net_test_attach_pending());
    TEST_ASSERT_EQUAL_INT(1, race_inits);
    TEST_ASSERT_EQUAL_INT(0, race_nested_attached);   /* nested caller skipped */
    TEST_ASSERT_TRUE(net_iface_attached(NET_IF_USB));
    /* Later attach passes leave an attached slot alone. */
    TEST_ASSERT_EQUAL_INT(0, net_test_attach_pending());
    net_poll();
    TEST_ASSERT_EQUAL_INT(1, race_inits);
    teardown();
}

/*
 * Scatter-gather TX: a driver with send_sg gets the pbuf chain as
 * segments that add up to the frame; NET_TX_HELD keeps the chain alive
 * until net_driver_tx_release(). Driven with a broadcast ping on a
 * fake usb0 (no ARP needed).
 */
static unsigned sg_calls, sg_nseg;
static size_t sg_total, sg_sum;
static void *sg_token;
static int sg_mode;   /* 0: copied, 1: held */
static int sg_send(const struct net_tx_seg *segs, unsigned nseg, size_t total, void *token)
{
    sg_calls++;
    sg_nseg = nseg;
    sg_total = total;
    sg_sum = 0;
    for (unsigned i = 0; i < nseg; i++) {
        sg_sum += segs[i].len;
    }
    sg_token = token;
    return sg_mode ? NET_TX_HELD : 0;
}

static const struct net_driver sg_usb = {
    .name = "test-sg-usb",
    .init = usb_init,
    .send = usb_send,
    .recv = usb_recv,
    .get_mac = usb_get_mac,
    .link_status = usb_link,
    .iface = NET_IF_USB,
    .send_sg = sg_send,
};

static void test_scatter_gather_send(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    eth_base = net_get_driver_class(NET_IF_ETH);
    usb_carrier = true;
    net_register_driver(&sg_usb);
    net_poll();
    TEST_ASSERT_TRUE(net_iface_attached(NET_IF_USB));
    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(NET_IF_USB,
                                                  net_ip4_addr(192, 168, 80, 2),
                                                  net_ip4_addr(255, 255, 255, 0), 0));
    uint32_t sent_before = usb_sent;
    sg_calls = 0;
    sg_mode = 1;
    (void)net_ping(net_ip4_addr(192, 168, 80, 255), 9, NULL, NULL);
    TEST_ASSERT_EQUAL_UINT(1, sg_calls);
    TEST_ASSERT_EQUAL_UINT32(sent_before, usb_sent);     /* no flattened send() */
    TEST_ASSERT_EQUAL_UINT(sg_total, sg_sum);
    TEST_ASSERT_EQUAL_UINT(14 + 20 + 8 + 32, sg_total);  /* eth + ip + icmp + payload */
    TEST_ASSERT_TRUE(sg_nseg >= 1);
    TEST_ASSERT_NOT_NULL(sg_token);
    struct pbuf *held = sg_token;
    TEST_ASSERT_EQUAL_INT(1, held->ref);                 /* only our hold is left */
    sys_prot_t lev = lwip_core_lock();
    net_driver_tx_release(sg_token);                     /* frees it */
    lwip_core_unlock(lev);
    sg_mode = 0;
    poll_ms(1100);   /* let the pending ping time out */
    teardown();
}

/* DHCP message type from an Ethernet frame (the phase tracer's parser). */
static size_t build_dhcp_frame(uint8_t *f, unsigned sport, unsigned dport, uint8_t type,
                               bool cookie)
{
    memset(f, 0, 400);
    f[12] = 0x08;
    f[13] = 0x00;
    uint8_t *ip = f + 14;
    ip[0] = 0x45;
    ip[9] = 17;
    uint8_t *udp = ip + 20;
    udp[0] = (uint8_t)(sport >> 8);
    udp[1] = (uint8_t)sport;
    udp[2] = (uint8_t)(dport >> 8);
    udp[3] = (uint8_t)dport;
    uint8_t *b = udp + 8;
    if (cookie) {
        b[236] = 99;
        b[237] = 130;
        b[238] = 83;
        b[239] = 99;
    }
    b[240] = 0;          /* a pad byte first */
    b[241] = 12;         /* hostname option, skipped */
    b[242] = 2;
    b[243] = 'x';
    b[244] = 'y';
    b[245] = 53;
    b[246] = 1;
    b[247] = type;
    b[248] = 255;
    return (size_t)(b + 249 - f);
}

static void test_dhcp_frame_type_parser(void)
{
    uint8_t f[400];
    size_t n = build_dhcp_frame(f, 68, 67, 1, true);
    TEST_ASSERT_EQUAL_INT(1, net_dhcp_frame_type(f, n));      /* DISCOVER */
    n = build_dhcp_frame(f, 67, 68, 2, true);
    TEST_ASSERT_EQUAL_INT(2, net_dhcp_frame_type(f, n));      /* OFFER */
    n = build_dhcp_frame(f, 67, 68, 5, true);
    TEST_ASSERT_EQUAL_INT(5, net_dhcp_frame_type(f, n));      /* ACK */
    n = build_dhcp_frame(f, 67, 68, 5, false);
    TEST_ASSERT_EQUAL_INT(0, net_dhcp_frame_type(f, n));      /* no cookie */
    n = build_dhcp_frame(f, 1234, 67, 1, true);
    TEST_ASSERT_EQUAL_INT(0, net_dhcp_frame_type(f, n));      /* wrong port */
    n = build_dhcp_frame(f, 68, 67, 1, true);
    TEST_ASSERT_EQUAL_INT(0, net_dhcp_frame_type(f, 100));    /* truncated */
    f[23] = 6;                                                /* TCP */
    TEST_ASSERT_EQUAL_INT(0, net_dhcp_frame_type(f, n));
    TEST_ASSERT_EQUAL_INT(0, net_dhcp_frame_type(NULL, 0));
}

/* A live lease measurement against QEMU's DHCP server: every phase is
 * seen, in order. */
static void test_dhcp_measure_phases(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    struct net_dhcp_timing d;
    TEST_ASSERT_EQUAL_INT(0, net_dhcp_measure(NET_IF_ETH, 5000, &d));
    TEST_ASSERT_TRUE(d.start_us != 0);
    TEST_ASSERT_TRUE(d.discover_us >= d.start_us);
    TEST_ASSERT_TRUE(d.offer_us > d.discover_us);
    TEST_ASSERT_TRUE(d.request_us >= d.offer_us);
    TEST_ASSERT_TRUE(d.ack_us > d.request_us);
    TEST_ASSERT_TRUE(d.bound_us >= d.ack_us);
    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(NET_IF_ETH, &info));
    TEST_ASSERT_EQUAL_INT(NET_DHCP_BOUND, info.dhcp_status);
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_dhcp_measure(7, 10, &d));
}

/* `ifconfig usb0 down`: no address, not routable, frames dropped; up
 * brings DHCP back. eth0 keeps the route throughout. */
static void test_admin_down_up(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    eth_base = net_get_driver_class(NET_IF_ETH);
    attach_usb(true);
    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(NET_IF_USB,
                                                  net_ip4_addr(192, 168, 81, 2),
                                                  net_ip4_addr(255, 255, 255, 0), 0));
    TEST_ASSERT_TRUE(net_iface_admin_up(NET_IF_USB));
    TEST_ASSERT_EQUAL_INT(0, net_iface_set_admin(NET_IF_USB, false));
    TEST_ASSERT_FALSE(net_iface_admin_up(NET_IF_USB));
    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(NET_IF_USB, &info));
    TEST_ASSERT_EQUAL_UINT32(0, info.ip_addr);
    TEST_ASSERT_FALSE(info.dhcp_enabled);
    TEST_ASSERT_EQUAL_INT(NET_IF_ETH, net_default_iface());
    /* Frames on the down interface do not reach lwIP. */
    struct net_stats s0, s1;
    net_get_stats_if(NET_IF_USB, &s0);
    net_poll();
    net_get_stats_if(NET_IF_USB, &s1);
    TEST_ASSERT_EQUAL_UINT64(s0.rx_packets, s1.rx_packets);
    /* A dhcp measurement refuses a down interface. */
    struct net_dhcp_timing d;
    TEST_ASSERT_EQUAL_INT(NET_E_NOT_INIT, net_dhcp_measure(NET_IF_USB, 10, &d));
    TEST_ASSERT_EQUAL_INT(0, net_iface_set_admin(NET_IF_USB, true));
    TEST_ASSERT_TRUE(net_iface_admin_up(NET_IF_USB));
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(NET_IF_USB, &info));
    TEST_ASSERT_TRUE(info.dhcp_enabled);
    teardown();
}

/*
 * No lost wakeup: net_pump checks for work, then sleeps; an interrupt's
 * net_driver_rx_wake() can land between the two. The wake must make the
 * next sleep return at once. Played here by the test task itself as the
 * pump: wake first, then sleep 500 ms, which must end immediately.
 */
extern void net_test_set_pump_task(struct task *t);
static void test_pump_wake_not_lost(void)
{
    net_test_set_pump_task(task_current());
    uint32_t wakes = net_get_rx_wake_count();
    net_driver_rx_wake();                 /* "IRQ" before the sleep */
    uint32_t t0 = sys_now();
    task_sleep_ms(500);   /* what net_pump sleeps in */
    uint32_t slept = sys_now() - t0;
    net_test_set_pump_task(NULL);
    TEST_ASSERT_EQUAL_UINT32(wakes + 1, net_get_rx_wake_count());
    TEST_ASSERT_TRUE_MESSAGE(slept < 100, "wake before sleep was lost");
    /* Without a pending wake the sleep runs its course. */
    t0 = sys_now();
    task_sleep_ms(30);
    TEST_ASSERT_TRUE(sys_now() - t0 >= 25);
    /* Mode switch round trip. */
    int m = net_pump_get_mode();
    net_pump_set_mode(NET_PUMP_WAKE);
    TEST_ASSERT_EQUAL_INT(NET_PUMP_WAKE, net_pump_get_mode());
    net_pump_set_mode(NET_PUMP_POLL);
    TEST_ASSERT_EQUAL_INT(NET_PUMP_POLL, net_pump_get_mode());
    net_pump_set_mode(m);
}

/*
 * #1318: net_pump grace window for interrupt-less drivers. The decision
 * is a pure helper; the pump yields instead of sleeping while the last
 * activity on a NET_DRV_F_POLLED interface is younger than grace_ms.
 */
static void test_pump_grace_decision(void)
{
    /* Disabled, or no polled activity seen yet: always sleep. */
    TEST_ASSERT_FALSE(net_pump_in_grace(100, 100, true, 0));
    TEST_ASSERT_FALSE(net_pump_in_grace(100, 0, false, 2));
    /* Inside the window: yield. */
    TEST_ASSERT_TRUE(net_pump_in_grace(100, 100, true, 2));
    TEST_ASSERT_TRUE(net_pump_in_grace(101, 100, true, 2));
    /* Window over: sleep. */
    TEST_ASSERT_FALSE(net_pump_in_grace(102, 100, true, 2));
    TEST_ASSERT_FALSE(net_pump_in_grace(5000, 100, true, 2));
    /* sys_now() wrap: 0xFFFFFFFF -> 0 is 1 ms, still inside. */
    TEST_ASSERT_TRUE(net_pump_in_grace(0u, 0xFFFFFFFFu, true, 2));
    TEST_ASSERT_FALSE(net_pump_in_grace(1u, 0xFFFFFFFFu, true, 2));
    /* Default is on, and the setter round-trips. */
    uint32_t g = net_pump_get_grace_ms();
    TEST_ASSERT_EQUAL_UINT32(NET_PUMP_GRACE_MS_DEFAULT, g);
    TEST_ASSERT_TRUE(NET_PUMP_GRACE_MS_DEFAULT > 0);
    net_pump_set_grace_ms(0);
    TEST_ASSERT_EQUAL_UINT32(0, net_pump_get_grace_ms());
    net_pump_set_grace_ms(g);
}

/* Only NET_DRV_F_POLLED interfaces arm the grace window: traffic on an
 * interrupt-driven interface (eth0 here) must leave the counter alone,
 * so eth0's sleep-until-IRQ cadence is unchanged. */
extern uint64_t net_polled_activity_count(void);
static const struct net_driver fake_usb_polled = {
    .name = "test-fake-usb-polled",
    .init = usb_init,
    .send = usb_send,
    .recv = usb_recv,
    .get_mac = usb_get_mac,
    .link_status = usb_link,
    .iface = NET_IF_USB,
    .features = NET_DRV_F_POLLED,
};

static void test_pump_grace_counts_polled_only(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    uint8_t frame[60];
    memset(frame, 0, sizeof(frame));
    memset(frame, 0xFF, 6);            /* broadcast */
    frame[12] = 0x88;                  /* unknown ethertype: dropped by lwIP */
    frame[13] = 0xB5;

    /* Non-polled usb0: injecting on it does not count. */
    attach_usb(true);
    uint64_t c0 = net_polled_activity_count();
    (void)net_test_inject_rx_frame_if(NET_IF_USB, frame, sizeof(frame));
    (void)net_test_inject_rx_frame_if(NET_IF_ETH, frame, sizeof(frame));
    TEST_ASSERT_EQUAL_UINT64(c0, net_polled_activity_count());
    teardown();

    /* Polled usb0: its frames count, eth0's do not. */
    usb_carrier = true;
    net_register_driver(&fake_usb_polled);
    net_poll();
    TEST_ASSERT_TRUE(net_iface_attached(NET_IF_USB));
    c0 = net_polled_activity_count();
    (void)net_test_inject_rx_frame_if(NET_IF_ETH, frame, sizeof(frame));
    TEST_ASSERT_EQUAL_UINT64(c0, net_polled_activity_count());
    (void)net_test_inject_rx_frame_if(NET_IF_USB, frame, sizeof(frame));
    TEST_ASSERT_EQUAL_UINT64(c0 + 1, net_polled_activity_count());
    teardown();
}

/* Originated packets carry TTL 64, as Linux sends (lwIP default 255). */
static void test_default_ttl_is_64(void)
{
    TEST_ASSERT_EQUAL_INT(64, IP_DEFAULT_TTL);
}

/* The IRQ-side wake hook only counts and wakes; safe with no pump task
 * (test kernels run without net_pump) and from IRQs-off context. */
static void test_rx_wake_hook(void)
{
    uint32_t before = net_get_rx_wake_count();
    sys_prot_t lev = lwip_core_lock();   /* IRQs off, as in a handler */
    net_driver_rx_wake();
    net_driver_rx_wake();
    lwip_core_unlock(lev);
    TEST_ASSERT_EQUAL_UINT32(before + 2, net_get_rx_wake_count());
}

/* A full driver TX ring is counted as a retry, not a TX error. */
static bool busy_mode;
static int busy_send(const void *b, size_t l)
{
    (void)b;
    (void)l;
    return busy_mode ? NET_E_BUSY : 0;
}

static const struct net_driver busy_usb = {
    .name = "test-busy-usb",
    .init = usb_init,
    .send = busy_send,
    .recv = usb_recv,
    .get_mac = usb_get_mac,
    .link_status = usb_link,
    .iface = NET_IF_USB,
};

static void test_tx_ring_full_is_not_an_error(void)
{
    if (!eth_ready()) {
        TEST_IGNORE_MESSAGE("eth0 not up");
    }
    eth_base = net_get_driver_class(NET_IF_ETH);
    usb_carrier = true;
    busy_mode = true;
    net_register_driver(&busy_usb);
    net_poll();
    TEST_ASSERT_TRUE(net_iface_attached(NET_IF_USB));
    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(NET_IF_USB,
                                                  net_ip4_addr(192, 168, 79, 2),
                                                  net_ip4_addr(255, 255, 255, 0), 0));
    struct net_stats s0, s1;
    net_get_stats_if(NET_IF_USB, &s0);
    /* Broadcast ping on usb0's subnet: no ARP needed, goes to send(). */
    (void)net_ping(net_ip4_addr(192, 168, 79, 255), 7, NULL, NULL);
    net_get_stats_if(NET_IF_USB, &s1);
    TEST_ASSERT_TRUE(s1.tx_busy > s0.tx_busy);
    TEST_ASSERT_EQUAL_UINT64(s0.tx_errors, s1.tx_errors);
    busy_mode = false;
    poll_ms(1100);   /* let the pending ping time out */
    teardown();
}

static void test_bad_index_arguments(void)
{
    struct net_info info;
    struct net_link_stats ls;
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_get_info_if(5, &info));
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_get_info_if(-1, &info));
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_get_link_stats_if(2, &ls));
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_set_static_ip_if(9, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_enable_dhcp_if(9));
    TEST_ASSERT_FALSE(net_iface_attached(7));
}

/*
 * The live tests below need eth0's carrier. On jetson-nano-2 the RTL8168
 * negotiates for about 4 s after each net_init, and the suite before this
 * one ends with a net_init; test_net_require used to wait out that window
 * only because usb0 was missing (#1383), so with usb0 back these tests
 * started before eth0 had a link and skipped. Wait (bounded) for eth0's
 * carrier when eth0 is attached; on QEMU the virtio link is up at once.
 * Returns the milliseconds waited, or -1 if eth0 did not come up.
 */
#define ETH_CARRIER_WAIT_MS 10000u

static int wait_for_eth0_carrier(void)
{
    if (!net_iface_attached(NET_IF_ETH) || net_get_driver_class(NET_IF_ETH) == NULL) {
        return -1;
    }
    struct net_info e;
    uint32_t t0 = sys_now();
    for (;;) {
        net_poll();
        if (net_get_info_if(NET_IF_ETH, &e) == 0 && e.link_up) {
            return (int)(sys_now() - t0);
        }
        if (sys_now() - t0 >= ETH_CARRIER_WAIT_MS) {
            return -1;
        }
    }
}

int test_suite_netif_multi(void)
{
    UnityBegin("test_netif_multi.c");
    int waited = wait_for_eth0_carrier();
    if (waited < 0) {
        uart_printf("[netif-multi] eth0 carrier not up after %u ms (or eth0 absent)\n",
                    ETH_CARRIER_WAIT_MS);
    } else {
        uart_printf("[netif-multi] eth0 carrier up after %d ms\n", waited);
    }
    RUN_TEST(test_route_pick_policy);
    RUN_TEST(test_names_and_lookup);
    RUN_TEST(test_register_by_class);
    RUN_TEST(test_hot_attach_usb0_beside_eth0);
    RUN_TEST(test_default_route_follows_eth0_carrier);
    RUN_TEST(test_source_routing);
    RUN_TEST(test_link_events_and_counters_per_iface);
    RUN_TEST(test_detach_leaves_eth0_default);
    RUN_TEST(test_attach_inits_driver_once);
    RUN_TEST(test_default_ttl_is_64);
    RUN_TEST(test_dhcp_frame_type_parser);
    RUN_TEST(test_dhcp_measure_phases);
    RUN_TEST(test_admin_down_up);
    RUN_TEST(test_scatter_gather_send);
    RUN_TEST(test_rx_wake_hook);
    RUN_TEST(test_pump_wake_not_lost);
    RUN_TEST(test_pump_grace_decision);
    RUN_TEST(test_pump_grace_counts_polled_only);
    RUN_TEST(test_tx_ring_full_is_not_an_error);
    RUN_TEST(test_bad_index_arguments);
    teardown();
    return UnityEnd();
}
