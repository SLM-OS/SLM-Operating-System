/*
 * test_net_link.c - Carrier (link) contract between a NIC driver and the
 * net layer (#25, net_driver.h).
 *
 * A fake driver stands in for a NIC with a link-change interrupt: its
 * carrier level is a variable, and its "IRQ" is a direct call to
 * net_driver_link_event(). Frames still go through the registered
 * driver (virtio-net on QEMU), so DHCP against QEMU's SLIRP server works
 * for the lease tests. Runs after test_net.c, which brings the netif up;
 * every test is ignored when it is not up.
 */
#include "unity.h"
#include "test_net_skip.h"
#include "test_harness.h"
#include "../include/net.h"
#include "../include/net_driver.h"
#include "arch/sys_arch.h"   /* sys_now() */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

extern void sleep_ms(uint32_t ms);
extern void net_test_force_boot_deferred_dhcp_if(int idx);

static const struct net_driver *base_drv;
static bool fake_carrier;

static int fake_init(void) { return 0; }
static int fake_send(const void *buf, size_t len) { return base_drv->send(buf, len); }
/* While set, the fake hands lwIP no frames (the base driver keeps them
 * queued): lets a test run one net_poll before an instant SLIRP reply
 * can complete a DHCP exchange. */
static bool fake_rx_hold;
static int fake_recv(void *buf, size_t max)
{
    return fake_rx_hold ? 0 : base_drv->recv(buf, max);
}
static void fake_get_mac(uint8_t mac[6]) { base_drv->get_mac(mac); }
static bool fake_link_status(void) { return fake_carrier; }
static void fake_tx_reap(void)
{
    if (base_drv->tx_reap) {
        base_drv->tx_reap();
    }
}

/* Not const: setup() gives it the wrapped driver's interface slot. */
static struct net_driver fake_drv = {
    .name = "test-link-fake",
    .init = fake_init,
    .send = fake_send,
    .recv = fake_recv,
    .get_mac = fake_get_mac,
    .link_status = fake_link_status,
    .tx_reap = fake_tx_reap,
};

/*
 * The interface under test, pinned in setup(): the slot of the driver
 * the fake wraps (the primary interface when setup ran), and the static
 * address the tests use on it (its own address, or TEST-NET-1 if it had
 * none). Every call below names this interface: the fake used to take
 * the eth0 slot and the reads followed the primary, which on
 * jetson-nano-2 is usb0 (#1409).
 */
static int test_idx;
static uint32_t test_ip, test_nm, test_gw;

/* What a driver's link-change IRQ does: level first, then the event. */
static void fake_irq(bool up)
{
    fake_carrier = up;
    net_driver_link_event_from(&fake_drv, up);
}

/* Saved once per suite run, not per test: a test that stops on a failed
 * assert skips teardown() and may leave a short timeout behind. */
static uint32_t saved_timeout;

/* False (test ignored by the caller) when the netif is not up. Unity's
 * asserts return from the enclosing function, so none are used here. */
/* Why the last setup() returned false, printed as the test's skip
 * reason (#1347: a named reason, never "network not initialized"). */
static const char *setup_why = NET_NOT_UP_SKIP;

static bool setup(bool carrier)
{
    fake_rx_hold = false;
    /* A failed assert returns before teardown(): put the real driver
     * back first, or the fake would wrap itself. */
    if (base_drv != NULL && net_get_driver_class((enum net_if_class)fake_drv.iface) == &fake_drv) {
        net_register_driver(base_drv);
    }
    if (!net_is_up()) {
        setup_why = NET_NOT_UP_SKIP;
        return false;
    }
    if (net_get_driver() == NULL) {
        setup_why = "no driver in the default interface slot";
        return false;
    }
    base_drv = net_get_driver();
    test_idx = base_drv->iface;
    struct net_info cur;
    if (net_get_info_if(test_idx, &cur) != 0) {
        setup_why = "net_get_info_if on the default interface failed";
        return false;
    }
    if (cur.ip_addr != 0) {
        test_ip = cur.ip_addr;
        test_nm = cur.netmask;
        test_gw = cur.gateway;
    } else {
        test_ip = net_ip4_addr(192, 0, 2, 10);
        test_nm = net_ip4_addr(255, 255, 255, 0);
        test_gw = net_ip4_addr(192, 0, 2, 1);
    }
    if (net_set_static_ip_if(test_idx, test_ip, test_nm, test_gw) != 0) {
        setup_why = "net_set_static_ip_if on the default interface failed";
        return false;
    }
    fake_drv.iface = base_drv->iface;
    fake_drv.tx_depth = base_drv->tx_depth;
    fake_carrier = carrier;
    net_register_driver(&fake_drv);
    net_poll();   /* lwIP takes the fake's level; consumes any stale latch */
    net_poll();
    return true;
}

static void teardown(void)
{
    (void)net_set_static_ip_if(test_idx, test_ip, test_nm, test_gw);
    net_register_driver(base_drv);
    net_poll();
    net_set_dhcp_timeout_ms(saved_timeout);
}

static struct net_link_stats stats(void)
{
    struct net_link_stats s;
    memset(&s, 0, sizeof(s));
    (void)net_get_link_stats_if(test_idx, &s);   /* NULL is the only failure; tested below */
    return s;
}

static void test_link_stats_rejects_null(void)
{
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_get_link_stats(NULL));
}

/* A down+up between two polls is invisible in the level; the event
 * makes net_poll replay it to lwIP. */
static void test_bounce_between_polls_is_replayed(void)
{
    if (!setup(true)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    struct net_link_stats a = stats();
    fake_irq(false);
    fake_irq(true);
    net_poll();
    struct net_link_stats b = stats();
    TEST_ASSERT_EQUAL_UINT(a.driver_events + 2u, b.driver_events);
    TEST_ASSERT_EQUAL_UINT(a.bounces_replayed + 1u, b.bounces_replayed);
    TEST_ASSERT_EQUAL_UINT(a.down_transitions + 1u, b.down_transitions);
    TEST_ASSERT_EQUAL_UINT(a.up_transitions + 1u, b.up_transitions);

    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(test_idx, &info));
    TEST_ASSERT_TRUE(info.link_up);

    /* The latch was consumed: the next poll replays nothing. */
    net_poll();
    TEST_ASSERT_EQUAL_UINT(b.bounces_replayed, stats().bounces_replayed);
    teardown();
}

static void test_up_event_alone_is_not_a_bounce(void)
{
    if (!setup(true)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    struct net_link_stats a = stats();
    fake_irq(true);
    net_poll();
    struct net_link_stats b = stats();
    TEST_ASSERT_EQUAL_UINT(a.bounces_replayed, b.bounces_replayed);
    TEST_ASSERT_EQUAL_UINT(a.up_transitions, b.up_transitions);
    TEST_ASSERT_EQUAL_UINT(a.down_transitions, b.down_transitions);
    teardown();
}

/* A cable pull longer than a poll: plain level transitions, no replay. */
static void test_level_down_then_up(void)
{
    if (!setup(true)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    struct net_link_stats a = stats();
    struct net_info info;

    fake_irq(false);
    net_poll();
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(test_idx, &info));
    TEST_ASSERT_FALSE(info.link_up);
    struct net_link_stats b = stats();
    TEST_ASSERT_EQUAL_UINT(a.down_transitions + 1u, b.down_transitions);
    TEST_ASSERT_TRUE(b.last_change_ms != 0);

    fake_irq(true);
    net_poll();
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(test_idx, &info));
    TEST_ASSERT_TRUE(info.link_up);
    struct net_link_stats c = stats();
    TEST_ASSERT_EQUAL_UINT(b.up_transitions + 1u, c.up_transitions);
    TEST_ASSERT_EQUAL_UINT(a.bounces_replayed, c.bounces_replayed);
    teardown();
}

/* A down event that arrives after the poll already saw the level go
 * down (driver updated the level, IRQ delivered late) must not turn the
 * later up into a second, replayed bounce. */
static void test_late_down_event_is_not_double_counted(void)
{
    if (!setup(true)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    struct net_link_stats a = stats();
    fake_carrier = false;           /* level first ... */
    net_poll();                     /* ... poll sees it ... */
    net_driver_link_event_from(&fake_drv, false);   /* ... then the event lands */
    fake_irq(true);
    net_poll();
    net_poll();
    struct net_link_stats b = stats();
    TEST_ASSERT_EQUAL_UINT(a.down_transitions + 1u, b.down_transitions);
    TEST_ASSERT_EQUAL_UINT(a.up_transitions + 1u, b.up_transitions);
    TEST_ASSERT_EQUAL_UINT(a.bounces_replayed, b.bounces_replayed);
    teardown();
}

/* DHCP timed out to the static fallback; plugging into a network with a
 * server (carrier down, then up) restarts DHCP. */
static void test_dhcp_restarts_on_carrier_after_fallback(void)
{
    if (!setup(true)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    net_set_dhcp_timeout_ms(0);
    TEST_ASSERT_EQUAL_INT(0, net_enable_dhcp_if(test_idx));
    TEST_ASSERT_EQUAL_INT(1, net_dhcp_check_timeout());
    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(test_idx, &info));
    TEST_ASSERT_EQUAL_INT(NET_DHCP_FAILED, info.dhcp_status);

    net_set_dhcp_timeout_ms(5000);
    struct net_link_stats a = stats();
    fake_irq(false);
    net_poll();
    fake_irq(true);
    net_poll();
    struct net_link_stats b = stats();
    TEST_ASSERT_EQUAL_UINT(a.dhcp_carrier_restarts + 1u, b.dhcp_carrier_restarts);
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(test_idx, &info));
    TEST_ASSERT_TRUE(info.dhcp_enabled);
    TEST_ASSERT_NOT_EQUAL(NET_DHCP_FAILED, info.dhcp_status);
    teardown();
}

/* An operator-set static address is not replaced by DHCP on a flap. */
static void test_static_ip_survives_carrier_flap(void)
{
    if (!setup(true)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    /* Arm the retry, then override it with a static address. */
    net_set_dhcp_timeout_ms(0);
    TEST_ASSERT_EQUAL_INT(0, net_enable_dhcp_if(test_idx));
    TEST_ASSERT_EQUAL_INT(1, net_dhcp_check_timeout());
    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(test_idx, test_ip, test_nm, test_gw));
    struct net_link_stats a = stats();
    fake_irq(false);
    net_poll();
    fake_irq(true);
    net_poll();
    fake_irq(false);
    fake_irq(true);
    net_poll();
    struct net_link_stats b = stats();
    TEST_ASSERT_EQUAL_UINT(a.dhcp_carrier_restarts, b.dhcp_carrier_restarts);
    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(test_idx, &info));
    TEST_ASSERT_FALSE(info.dhcp_enabled);
    TEST_ASSERT_EQUAL_INT(NET_DHCP_DISABLED, info.dhcp_status);
    TEST_ASSERT_EQUAL_HEX32(test_ip, info.ip_addr);
    teardown();
}

/* No cable at boot: auto-DHCP waits for carrier without blocking a
 * poll and without spending its fallback budget. */
static void test_cable_absent_boot_does_not_block(void)
{
    if (!setup(false)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    net_set_dhcp_timeout_ms(0);
    net_test_force_boot_deferred_dhcp_if(test_idx);

    uint32_t worst = 0;
    uint32_t t0 = sys_now();
    for (int i = 0; i < 50; i++) {
        uint32_t s = sys_now();
        net_poll();
        uint32_t d = sys_now() - s;
        if (d > worst) {
            worst = d;
        }
        TEST_ASSERT_EQUAL_INT(0, net_dhcp_check_timeout());
    }
    uint32_t total = sys_now() - t0;
    /* Generous bounds for QEMU TCG; a poll that waited for a lease or for
     * autonegotiation would take seconds. */
    TEST_ASSERT_LESS_THAN(200u, worst);
    TEST_ASSERT_LESS_THAN(2000u, total);

    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(test_idx, &info));
    TEST_ASSERT_FALSE(info.link_up);
    TEST_ASSERT_EQUAL_INT(NET_DHCP_PENDING, info.dhcp_status);
    TEST_ASSERT_EQUAL_HEX32(test_ip, info.ip_addr);

    /* Cable plugged in: DHCP starts now, with its full budget. */
    net_set_dhcp_timeout_ms(5000);
    fake_irq(true);
    net_poll();
    TEST_ASSERT_EQUAL_INT(0, net_dhcp_check_timeout());
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(test_idx, &info));
    TEST_ASSERT_TRUE(info.link_up);
    TEST_ASSERT_TRUE(info.dhcp_enabled);
    TEST_ASSERT_NOT_EQUAL(NET_DHCP_FAILED, info.dhcp_status);
    teardown();
}

static bool poll_until_bound(uint32_t ms)
{
    struct net_info info;
    uint32_t start = sys_now();
    while ((sys_now() - start) < ms) {
        net_poll();
        if (net_get_info_if(test_idx, &info) == 0 && info.dhcp_status == NET_DHCP_BOUND) {
            return true;
        }
    }
    return false;
}

/* A flap after the lease has been held longer than the DHCP timeout must
 * re-confirm the lease, not drop it for the static fallback address. */
static void test_flap_after_long_bind_keeps_lease(void)
{
    if (!setup(true)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    net_set_dhcp_timeout_ms(5000);
    TEST_ASSERT_EQUAL_INT(0, net_enable_dhcp_if(test_idx));
    if (!poll_until_bound(3000)) {
        teardown();
        TEST_IGNORE_MESSAGE("DHCP did not bind within 3 s (no SLIRP server?)");
        return;
    }
    /* Lease now older than the budget. */
    net_set_dhcp_timeout_ms(300);
    sleep_ms(400);

    /* Hold RX for the flap poll: SLIRP answers the REBOOT request at
     * once, and without the hold its ACK is consumed in the same
     * net_poll, before the fallback check, hiding a stale budget. */
    struct net_link_stats a = stats();
    fake_rx_hold = true;
    fake_irq(false);
    fake_irq(true);
    net_poll();             /* runs the fallback check after the flap */
    fake_rx_hold = false;
    /* The flap really reached the stack in that poll (replayed bounce),
     * so the check below ran against the re-confirming lease. */
    TEST_ASSERT_EQUAL_UINT(a.up_transitions + 1u, stats().up_transitions);
    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(test_idx, &info));
    TEST_ASSERT_NOT_EQUAL(NET_DHCP_FAILED, info.dhcp_status);

    net_set_dhcp_timeout_ms(5000);
    TEST_ASSERT_TRUE_MESSAGE(poll_until_bound(3000),
                             "lease not re-confirmed within 3 s after the flap");
    teardown();
}

/* The carrier log (flap tests read it with `net linklog`): one entry per
 * change, in order, on the boot clock, for the right interface. */
static void test_linklog_one_entry_per_change(void)
{
    if (!setup(true)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    uint32_t c0 = net_linklog_count();
    fake_irq(false);
    net_poll();
    net_poll();          /* no change: no entry */
    fake_irq(true);
    net_poll();
    net_poll();
    TEST_ASSERT_EQUAL_UINT(c0 + 2u, net_linklog_count());

    struct net_link_event ev[2];
    TEST_ASSERT_EQUAL_INT(2, net_linklog_read(ev, 2));
    TEST_ASSERT_FALSE(ev[0].up);
    TEST_ASSERT_TRUE(ev[1].up);
    TEST_ASSERT_FALSE(ev[0].replayed);
    TEST_ASSERT_FALSE(ev[1].replayed);
    TEST_ASSERT_EQUAL_UINT(c0 + 1u, ev[0].seq);
    TEST_ASSERT_EQUAL_UINT(c0 + 2u, ev[1].seq);
    TEST_ASSERT_TRUE(ev[1].us >= ev[0].us);
    TEST_ASSERT_TRUE(ev[0].us > 0);
    TEST_ASSERT_EQUAL_UINT(fake_drv.iface, ev[0].iface);
    teardown();
}

static void test_linklog_marks_replayed_bounce(void)
{
    if (!setup(true)) {
        TEST_IGNORE_MESSAGE(setup_why);
        return;
    }
    uint32_t c0 = net_linklog_count();
    fake_irq(false);
    fake_irq(true);
    net_poll();
    TEST_ASSERT_EQUAL_UINT(c0 + 2u, net_linklog_count());
    struct net_link_event ev[2];
    TEST_ASSERT_EQUAL_INT(2, net_linklog_read(ev, 2));
    TEST_ASSERT_FALSE(ev[0].up);
    TEST_ASSERT_TRUE(ev[1].up);
    TEST_ASSERT_TRUE(ev[0].replayed);
    TEST_ASSERT_TRUE(ev[1].replayed);
    teardown();
}

static void test_linklog_read_bounds(void)
{
    struct net_link_event ev[NET_LINKLOG_LEN + 4];
    TEST_ASSERT_EQUAL_INT(0, net_linklog_read(NULL, 4));
    TEST_ASSERT_EQUAL_INT(0, net_linklog_read(ev, 0));
    uint32_t total = net_linklog_count();
    int n = net_linklog_read(ev, NET_LINKLOG_LEN + 4);
    TEST_ASSERT_EQUAL_INT(total < NET_LINKLOG_LEN ? (int)total : NET_LINKLOG_LEN, n);
    if (n > 0) {
        struct net_link_event last;
        TEST_ASSERT_EQUAL_INT(1, net_linklog_read(&last, 1));
        TEST_ASSERT_EQUAL_UINT(total, last.seq);           /* newest */
        TEST_ASSERT_EQUAL_UINT(total, ev[n - 1].seq);      /* oldest first */
    }
}

int test_suite_net_link(void)
{
    UnityBegin("test_net_link.c");
    saved_timeout = net_get_dhcp_timeout_ms();
    RUN_TEST(test_link_stats_rejects_null);
    RUN_TEST(test_bounce_between_polls_is_replayed);
    RUN_TEST(test_up_event_alone_is_not_a_bounce);
    RUN_TEST(test_level_down_then_up);
    RUN_TEST(test_late_down_event_is_not_double_counted);
    RUN_TEST(test_dhcp_restarts_on_carrier_after_fallback);
    RUN_TEST(test_static_ip_survives_carrier_flap);
    RUN_TEST(test_cable_absent_boot_does_not_block);
    RUN_TEST(test_flap_after_long_bind_keeps_lease);
    RUN_TEST(test_linklog_one_entry_per_change);
    RUN_TEST(test_linklog_marks_replayed_bounce);
    RUN_TEST(test_linklog_read_bounds);
    if (net_get_driver() == &fake_drv && base_drv != NULL) {
        net_register_driver(base_drv);
        net_poll();
    }
    net_set_dhcp_timeout_ms(saved_timeout);
    return UnityEnd();
}
