/*
 * Test suite network requirement (#1347).
 *
 * On every board with a NIC the suite requires:
 *   1. at least one interface reaching DHCP (bound, non-zero address);
 *   2. an on-board TCP round trip over the loopback interface
 *      (127.0.0.1), through lwIP's whole TCP path.
 *
 * A skip is allowed only with a named reason printed, never "network
 * not initialized": if net_init() fails on a board that has a NIC
 * driver, that is the failure #1347 hid, and it fails here, with the
 * driver error in the message. The one exception is a NIC with no
 * carrier at init (every failed driver returned NET_E_LINK_DOWN: no
 * cable, or the switch port down): DHCP then skips by that name, and
 * the loopback round trip still runs, on the stack alone.
 *
 * Runs after test_suite_net, which brings the network up.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/net.h"
#include "../include/net_driver.h"
#include "../include/arch/sys_arch.h"
#include "../include/kprintf.h"
#include "lwip/tcp.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/timeouts.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* How long the requirement waits for a DHCP bind. A Jetson cold boot
 * reaches eth0 carrier about 3 s after the chip opens, and the bind
 * follows within a few seconds; QEMU SLIRP binds at once. */
#define REQ_DHCP_WAIT_MS   20000u
#define REQ_LOOP_WAIT_MS   5000u
#define REQ_LOOP_PORT      5099u
#define REQ_LOOP_BYTES     1460u    /* one full-MSS segment's worth */

/* True when the platform has no NIC driver at all. Every platform the
 * suite runs on has one today (virtio-net, MACB, RTL8168, CDC-ECM), so
 * this named skip is for a future build without one. */
static bool no_nic_driver(void)
{
    return net_get_driver() == NULL && net_get_driver_class(NET_IF_ETH) == NULL &&
           net_get_driver_class(NET_IF_USB) == NULL;
}

/* Brings the network up if a previous suite did not (net_init returns 0
 * at once when it is already initialized). NULL on success; otherwise
 * the failure, by name (the driver error). A link is not required here:
 * a carrier comes some seconds after the NIC opens, and the DHCP test
 * waits for it; the loopback test needs none. */
static bool req_no_link;   /* last net_init returned NET_E_LINK_DOWN */

static const char *net_up_failure(void)
{
    int rc = net_init();
    req_no_link = (rc == NET_E_LINK_DOWN);
    if (rc != 0) {
        static char msg[96];
        uart_snprintf(msg, sizeof(msg), "net_init failed: %d (%s)", rc, net_strerror(rc));
        return msg;
    }
    return NULL;
}

#define REQ_NO_LINK_SKIP "NIC present, no link at init: no carrier (cable or switch port)"

/* Common prologue: named skip, or named failure. allow_no_link: the
 * test can run without a NIC link (loopback, on the stack alone);
 * otherwise no link is the named skip. Any other net_init failure
 * fails by name. */
#define REQUIRE_NET_UP(allow_no_link)                                  \
    do {                                                               \
        if (no_nic_driver()) {                                         \
            TEST_IGNORE_MESSAGE("no NIC driver on this platform");     \
        }                                                              \
        const char *why_ = net_up_failure();                           \
        if (why_ != NULL && req_no_link && !(allow_no_link)) {         \
            TEST_IGNORE_MESSAGE(REQ_NO_LINK_SKIP);                     \
        }                                                              \
        if (why_ != NULL && !(req_no_link && net_stack_initialized())) { \
            TEST_FAIL_MESSAGE(why_);                                   \
        }                                                              \
    } while (0)

static void test_net_require_dhcp_bound(void)
{
    REQUIRE_NET_UP(false);
    /* Ask for DHCP on every attached interface that is not bound now,
     * with this test's own timeout: suites before it set static
     * addresses and short DHCP timeouts (5 ms), and a failed assertion
     * returns before they restore them. The requirement is that the
     * board can get a lease, not that it still holds one from boot. */
    uint32_t saved_timeout = net_get_dhcp_timeout_ms();
    net_set_dhcp_timeout_ms(REQ_DHCP_WAIT_MS);
    for (int i = 0; i < NET_MAX_IFACES; i++) {
        struct net_info info;
        if (net_iface_attached(i) && net_get_info_if(i, &info) == 0 &&
            info.dhcp_status != NET_DHCP_BOUND) {
            int rc = net_enable_dhcp_if(i);
            uart_printf("[net-require] %s: dhcp requested (rc=%d)\n", net_iface_name(i), rc);
        }
    }
    int bound = -1;
    uint32_t start = sys_now();
    while (bound < 0 && (sys_now() - start) < REQ_DHCP_WAIT_MS) {
        net_poll();
        for (int i = 0; i < NET_MAX_IFACES && bound < 0; i++) {
            struct net_info info;
            if (net_iface_attached(i) && net_get_info_if(i, &info) == 0 &&
                info.dhcp_status == NET_DHCP_BOUND && info.ip_addr != 0) {
                bound = i;
            }
        }
    }
    /* One line per interface, whatever the result, so a failure (or the
     * pass) shows which interface bound. */
    for (int i = 0; i < NET_MAX_IFACES; i++) {
        struct net_info info;
        char ip[16];
        if (!net_iface_attached(i) || net_get_info_if(i, &info) != 0) {
            uart_printf("[net-require] %s: not attached\n", net_iface_name(i));
            continue;
        }
        uart_printf("[net-require] %s: link %s, dhcp %s, inet %s\n", net_iface_name(i),
                    info.link_up ? "up" : "down",
                    info.dhcp_status == NET_DHCP_BOUND ? "bound" :
                    info.dhcp_enabled ? "not bound" : "off",
                    net_ip_to_str(info.ip_addr, ip));
    }
    net_set_dhcp_timeout_ms(saved_timeout);
    TEST_ASSERT_MESSAGE(bound >= 0, "no interface reached a DHCP bind within 20 s");
}

/* ---- loopback TCP round trip ---- */

static struct {
    struct tcp_pcb *listener;
    struct tcp_pcb *server;     /* accepted side: echoes */
    struct tcp_pcb *client;
    bool connected;
    bool failed;
    uint32_t echoed;            /* bytes the server sent back */
    uint32_t got;               /* bytes the client received */
    bool match;
    uint8_t tx[REQ_LOOP_BYTES];
} lp;

static err_t lp_server_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (p == NULL || err != ERR_OK) {
        if (p != NULL) {
            pbuf_free(p);
        }
        return ERR_OK;
    }
    for (struct pbuf *q = p; q != NULL; q = q->next) {
        if (tcp_write(pcb, q->payload, q->len, TCP_WRITE_FLAG_COPY) != ERR_OK) {
            lp.failed = true;
            break;
        }
        lp.echoed += q->len;
    }
    tcp_recved(pcb, p->tot_len);
    (void)tcp_output(pcb);
    pbuf_free(p);
    return ERR_OK;
}

static err_t lp_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || newpcb == NULL) {
        lp.failed = true;
        return ERR_VAL;
    }
    lp.server = newpcb;
    tcp_recv(newpcb, lp_server_recv);
    return ERR_OK;
}

static err_t lp_client_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (p == NULL || err != ERR_OK) {
        if (p != NULL) {
            pbuf_free(p);
        }
        return ERR_OK;
    }
    for (struct pbuf *q = p; q != NULL; q = q->next) {
        const uint8_t *b = q->payload;
        for (uint16_t k = 0; k < q->len; k++) {
            if (lp.got >= REQ_LOOP_BYTES || b[k] != lp.tx[lp.got]) {
                lp.match = false;
            }
            lp.got++;
        }
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static err_t lp_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK) {
        lp.failed = true;
        return err;
    }
    lp.connected = true;
    if (tcp_write(pcb, lp.tx, REQ_LOOP_BYTES, TCP_WRITE_FLAG_COPY) != ERR_OK) {
        lp.failed = true;
    }
    (void)tcp_output(pcb);
    return ERR_OK;
}

static void lp_client_err(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    lp.client = NULL;           /* lwIP freed it */
    lp.failed = true;
}

static void lp_close_all(void)
{
    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *pcbs[3] = { lp.client, lp.server, lp.listener };
    for (int i = 0; i < 3; i++) {
        if (pcbs[i] == NULL) {
            continue;
        }
        if (i < 2) {
            tcp_arg(pcbs[i], NULL);
            tcp_recv(pcbs[i], NULL);
            tcp_err(pcbs[i], NULL);
        }
        if (tcp_close(pcbs[i]) != ERR_OK) {
            tcp_abort(pcbs[i]);
        }
    }
    lp.client = lp.server = lp.listener = NULL;
    lwip_core_unlock(lev);
}

/* Moves loopback frames along. With a NIC up, net_poll does it (it ends
 * with netif_poll_all). With no link, net_init left the stack up but no
 * interface attached and net_poll returns at once, so drive the loopback
 * interface and lwIP's timers directly, under the core lock. */
static void lp_pump(void)
{
    if (!req_no_link) {
        net_poll();
        return;
    }
    sys_prot_t lev = lwip_core_lock();
    netif_poll_all();
    sys_check_timeouts();
    lwip_core_unlock(lev);
}

static void test_net_require_loopback_tcp_round_trip(void)
{
    REQUIRE_NET_UP(true);
    if (req_no_link) {
        uart_printf("[net-require] loopback: no NIC link, round trip on the stack alone\n");
    }
    memset(&lp, 0, sizeof(lp));
    lp.match = true;
    for (uint32_t i = 0; i < REQ_LOOP_BYTES; i++) {
        lp.tx[i] = (uint8_t)(i * 7u + 13u);
    }
    ip_addr_t lo;
    IP_ADDR4(&lo, 127, 0, 0, 1);

    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *l = tcp_new_ip_type(IPADDR_TYPE_V4);
    err_t berr = l != NULL ? tcp_bind(l, &lo, REQ_LOOP_PORT) : ERR_MEM;
    if (berr == ERR_OK) {
        lp.listener = tcp_listen(l);
        if (lp.listener == NULL) {
            tcp_close(l);
        } else {
            tcp_accept(lp.listener, lp_accept);
        }
    } else if (l != NULL) {
        tcp_close(l);
    }
    err_t cerr = ERR_MEM;
    if (lp.listener != NULL) {
        lp.client = tcp_new_ip_type(IPADDR_TYPE_V4);
        if (lp.client != NULL) {
            tcp_recv(lp.client, lp_client_recv);
            tcp_err(lp.client, lp_client_err);
            cerr = tcp_connect(lp.client, &lo, REQ_LOOP_PORT, lp_connected);
        }
    }
    lwip_core_unlock(lev);

    if (lp.listener == NULL || cerr != ERR_OK) {
        lp_close_all();
        TEST_FAIL_MESSAGE(lp.listener == NULL ? "listen on 127.0.0.1 failed"
                                              : "connect to 127.0.0.1 failed");
        return;
    }
    uint32_t start = sys_now();
    while (!lp.failed && lp.got < REQ_LOOP_BYTES && (sys_now() - start) < REQ_LOOP_WAIT_MS) {
        lp_pump();
    }
    uint32_t ms = sys_now() - start;
    uart_printf("[net-require] loopback: connected=%d echoed=%u got=%u match=%d in %u ms\n",
                lp.connected ? 1 : 0, (unsigned)lp.echoed, (unsigned)lp.got,
                lp.match ? 1 : 0, (unsigned)ms);
    bool failed = lp.failed;
    bool connected = lp.connected;
    uint32_t got = lp.got;
    bool match = lp.match;
    lp_close_all();
    TEST_ASSERT_FALSE_MESSAGE(failed, "loopback connection failed or reset");
    TEST_ASSERT_TRUE_MESSAGE(connected, "loopback connect did not complete");
    TEST_ASSERT_TRUE_MESSAGE(got == REQ_LOOP_BYTES, "loopback echo short");
    TEST_ASSERT_TRUE_MESSAGE(match, "loopback echo bytes differ");
}

int test_suite_net_require(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_net_require_dhcp_bound);
    RUN_TEST(test_net_require_loopback_tcp_round_trip);
    return UNITY_END();
}
