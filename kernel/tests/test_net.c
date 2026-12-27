/*
 * test_net.c - Networking Tests for SLM-OS
 *
 * Tests networking utility functions and API behavior.
 * Note: Hardware-dependent tests (actual packet I/O) require VirtIO
 * and are tested interactively via shell commands.
 */

#include "unity.h"
#include "test_net_skip.h"

/* #1347: how long test_net_init_live waits for a carrier after net_init,
 * and the named reason the live tests after it print when the network is
 * not up (test_net_init_live reports why, as a failure). */
#define NET_LIVE_LINK_WAIT_MS 10000u

#if defined(ENABLE_NETWORKING)
#include "../include/net.h"
#include "../include/tcp_shell_server.h"
#include "../include/tcp_telemetry_server.h"
#include "../include/shell_io_tcp.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/*
 * Virtqueue tests use the MMIO driver's virtqueue_add_buf/get_buf
 * implementations which are only compiled for QEMU_VIRT. The x86-64
 * PCI driver has its own virtqueue code with the same ring format.
 */
#if defined(PLATFORM_QEMU_VIRT)
#include "../include/virtio.h"
int virtqueue_add_buf(struct virtqueue *vq, void *addr, uint32_t len, bool write);
int virtqueue_get_buf(struct virtqueue *vq, uint32_t *len);
#endif

/* ============================================================================
 * IP Address Utility Tests
 * ============================================================================ */

/*
 * Test: net_ip4_addr creates correct network byte order address
 */
static void test_net_ip4_addr_basic(void)
{
    /* 10.0.2.15 in network byte order (little endian host) */
    uint32_t addr = net_ip4_addr(10, 0, 2, 15);

    /* In network byte order on little-endian: 10 is LSB */
    uint8_t *bytes = (uint8_t *)&addr;
    TEST_ASSERT_EQUAL_UINT8(10, bytes[0]);
    TEST_ASSERT_EQUAL_UINT8(0, bytes[1]);
    TEST_ASSERT_EQUAL_UINT8(2, bytes[2]);
    TEST_ASSERT_EQUAL_UINT8(15, bytes[3]);
}

/*
 * Test: net_ip4_addr handles edge cases
 */
static void test_net_ip4_addr_edge_cases(void)
{
    /* 0.0.0.0 */
    uint32_t zero = net_ip4_addr(0, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX32(0, zero);

    /* 255.255.255.255 (broadcast) */
    uint32_t bcast = net_ip4_addr(255, 255, 255, 255);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFF, bcast);

    /* 127.0.0.1 (localhost) */
    uint32_t localhost = net_ip4_addr(127, 0, 0, 1);
    uint8_t *bytes = (uint8_t *)&localhost;
    TEST_ASSERT_EQUAL_UINT8(127, bytes[0]);
    TEST_ASSERT_EQUAL_UINT8(0, bytes[1]);
    TEST_ASSERT_EQUAL_UINT8(0, bytes[2]);
    TEST_ASSERT_EQUAL_UINT8(1, bytes[3]);
}

/*
 * Test: net_ip_to_str converts address to string correctly
 */
static void test_net_ip_to_str_basic(void)
{
    char buf[16];
    uint32_t addr = net_ip4_addr(192, 168, 1, 100);

    char *result = net_ip_to_str(addr, buf);

    TEST_ASSERT_EQUAL_PTR(buf, result);
    TEST_ASSERT_EQUAL_STRING("192.168.1.100", buf);
}

/*
 * Test: net_ip_to_str handles edge cases
 */
static void test_net_ip_to_str_edge_cases(void)
{
    char buf[16];

    /* 0.0.0.0 */
    net_ip_to_str(net_ip4_addr(0, 0, 0, 0), buf);
    TEST_ASSERT_EQUAL_STRING("0.0.0.0", buf);

    /* 255.255.255.255 */
    net_ip_to_str(net_ip4_addr(255, 255, 255, 255), buf);
    TEST_ASSERT_EQUAL_STRING("255.255.255.255", buf);

    /* Single digits */
    net_ip_to_str(net_ip4_addr(1, 2, 3, 4), buf);
    TEST_ASSERT_EQUAL_STRING("1.2.3.4", buf);

    /* Mixed digits */
    net_ip_to_str(net_ip4_addr(10, 0, 2, 15), buf);
    TEST_ASSERT_EQUAL_STRING("10.0.2.15", buf);
}

/*
 * Test: net_str_to_ip parses valid addresses
 */
static void test_net_str_to_ip_valid(void)
{
    uint32_t addr;
    int result;

    /* Standard address */
    result = net_str_to_ip("192.168.1.100", &addr);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_HEX32(net_ip4_addr(192, 168, 1, 100), addr);

    /* QEMU gateway */
    result = net_str_to_ip("10.0.2.2", &addr);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_HEX32(net_ip4_addr(10, 0, 2, 2), addr);

    /* Localhost */
    result = net_str_to_ip("127.0.0.1", &addr);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_HEX32(net_ip4_addr(127, 0, 0, 1), addr);

    /* All zeros */
    result = net_str_to_ip("0.0.0.0", &addr);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_HEX32(0, addr);

    /* Broadcast */
    result = net_str_to_ip("255.255.255.255", &addr);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFF, addr);
}

/*
 * Test: net_str_to_ip rejects invalid addresses
 */
static void test_net_str_to_ip_invalid(void)
{
    uint32_t addr;

    /* NULL inputs */
    /* All parse failures return NET_E_INVAL (#213) */
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip(NULL, &addr));
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("1.2.3.4", NULL));

    /* Too few octets */
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("1.2.3", &addr));
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("1.2", &addr));
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("1", &addr));

    /* Empty string */
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("", &addr));

    /* Invalid characters */
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("1.2.3.a", &addr));
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("abc.def.ghi.jkl", &addr));

    /* Value out of range (>255) */
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("256.1.2.3", &addr));
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("1.2.3.999", &addr));

    /* Too many digits in octet */
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, net_str_to_ip("1.2.3.1234", &addr));
}

/*
 * Test: IP address roundtrip (str -> addr -> str)
 */
static void test_net_ip_roundtrip(void)
{
    const char *test_addrs[] = {
        "10.0.2.15",
        "192.168.100.1",
        "172.16.0.254",
        "8.8.8.8",
        "0.0.0.0",
        "255.255.255.0",
    };

    for (size_t i = 0; i < sizeof(test_addrs) / sizeof(test_addrs[0]); i++) {
        uint32_t addr;
        char buf[16];

        /* Parse the string */
        int result = net_str_to_ip(test_addrs[i], &addr);
        TEST_ASSERT_EQUAL_INT(0, result);

        /* Convert back to string */
        net_ip_to_str(addr, buf);
        TEST_ASSERT_EQUAL_STRING(test_addrs[i], buf);
    }
}

/* ============================================================================
 * Error Code Tests (#213)
 * ============================================================================ */

/*
 * Test: net_strerror returns non-NULL descriptions for every enum value
 * and a catch-all for unknown codes.
 */
static void test_net_strerror_coverage(void)
{
    /* Every named enum value must have a string that isn't "unknown" */
    TEST_ASSERT_EQUAL_STRING("ok",                       net_strerror(NET_OK));
    TEST_ASSERT_EQUAL_STRING("unspecified error",        net_strerror(NET_E_GENERIC));
    TEST_ASSERT_EQUAL_STRING("network not initialized",  net_strerror(NET_E_NOT_INIT));
    TEST_ASSERT_EQUAL_STRING("no driver registered",     net_strerror(NET_E_NO_DRIVER));
    TEST_ASSERT_EQUAL_STRING("device not found",        net_strerror(NET_E_NO_DEVICE));
    TEST_ASSERT_EQUAL_STRING("out of memory",            net_strerror(NET_E_NO_MEM));
    TEST_ASSERT_EQUAL_STRING("busy",                     net_strerror(NET_E_BUSY));
    TEST_ASSERT_EQUAL_STRING("timeout",                  net_strerror(NET_E_TIMEOUT));
    TEST_ASSERT_EQUAL_STRING("invalid argument",         net_strerror(NET_E_INVAL));
    TEST_ASSERT_EQUAL_STRING("packet too large",         net_strerror(NET_E_TOO_LARGE));
    TEST_ASSERT_EQUAL_STRING("link down",                net_strerror(NET_E_LINK_DOWN));
    TEST_ASSERT_EQUAL_STRING("protocol error",           net_strerror(NET_E_PROTO));

    /* Unknown codes fall through to the catch-all */
    TEST_ASSERT_EQUAL_STRING("unknown", net_strerror(-999));
    TEST_ASSERT_EQUAL_STRING("unknown", net_strerror(42));
}

/*
 * Test (#1347): net_init's failure code. NET_E_LINK_DOWN only when every
 * driver that failed reported no link at init, so a NIC without a cable
 * is a named skip in the requirement while any real driver failure (or a
 * mix of the two) stays a failure. Pure: no driver, no net_init cycle.
 */
static void test_net_init_failure_code(void)
{
    const int all_down[] = { NET_E_LINK_DOWN, NET_E_LINK_DOWN };
    const int one_down[] = { NET_E_LINK_DOWN };
    const int mixed[]    = { NET_E_LINK_DOWN, -20 };
    const int generic[]  = { -1 };
    const int mixed_r[]  = { NET_E_GENERIC, NET_E_LINK_DOWN };

    TEST_ASSERT_EQUAL_INT(NET_E_LINK_DOWN, net_init_failure_code(all_down, 2));
    TEST_ASSERT_EQUAL_INT(NET_E_LINK_DOWN, net_init_failure_code(one_down, 1));
    TEST_ASSERT_EQUAL_INT(NET_E_GENERIC,   net_init_failure_code(mixed, 2));
    TEST_ASSERT_EQUAL_INT(NET_E_GENERIC,   net_init_failure_code(mixed_r, 2));
    TEST_ASSERT_EQUAL_INT(NET_E_GENERIC,   net_init_failure_code(generic, 1));
    TEST_ASSERT_EQUAL_INT(NET_E_GENERIC,   net_init_failure_code(all_down, 0));
    TEST_ASSERT_EQUAL_INT(NET_E_GENERIC,   net_init_failure_code(NULL, 2));
}

/*
 * Test: the existing error contract — every NET_E_* is negative, NET_OK
 * is zero — holds so that callers using `if (rc < 0)` still work.
 */
static void test_net_error_codes_are_negative(void)
{
    TEST_ASSERT_EQUAL_INT(0, NET_OK);
    TEST_ASSERT_TRUE(NET_E_GENERIC     < 0);
    TEST_ASSERT_TRUE(NET_E_NOT_INIT    < 0);
    TEST_ASSERT_TRUE(NET_E_NO_DRIVER   < 0);
    TEST_ASSERT_TRUE(NET_E_NO_DEVICE   < 0);
    TEST_ASSERT_TRUE(NET_E_NO_MEM      < 0);
    TEST_ASSERT_TRUE(NET_E_BUSY        < 0);
    TEST_ASSERT_TRUE(NET_E_TIMEOUT     < 0);
    TEST_ASSERT_TRUE(NET_E_INVAL       < 0);
    TEST_ASSERT_TRUE(NET_E_TOO_LARGE   < 0);
    TEST_ASSERT_TRUE(NET_E_LINK_DOWN   < 0);
    TEST_ASSERT_TRUE(NET_E_PROTO       < 0);
}

/* ============================================================================
 * Network State Tests
 * ============================================================================ */

/*
 * Test: net_is_up is callable without crash
 *
 * Smoke test: net_is_up() should return a valid boolean without faulting.
 * The actual value depends on whether a prior test already initialized
 * networking, so the return value is not asserted.
 */
static void test_net_is_up_before_init(void)
{
    bool is_up = net_is_up();
    (void)is_up;
    TEST_IGNORE_MESSAGE("smoke test: network state depends on test order");
}

/*
 * Test: net_get_info fails gracefully when network not initialized
 */
static void test_net_get_info_not_initialized(void)
{
    if (net_is_up()) {
        /* Network is already up, so get_info should work */
        struct net_info info;
        int result = net_get_info(&info);
        TEST_ASSERT_EQUAL_INT(NET_OK, result);
    } else {
        /* Network not initialized - should return NET_E_NOT_INIT (#213) */
        struct net_info info;
        int result = net_get_info(&info);
        TEST_ASSERT_EQUAL_INT(NET_E_NOT_INIT, result);
    }
}

/*
 * Test: net_get_info rejects NULL pointer
 */
static void test_net_get_info_null_pointer(void)
{
    /* NULL check runs before the init check (#213) */
    int result = net_get_info(NULL);
    TEST_ASSERT_EQUAL_INT(NET_E_INVAL, result);
}

/*
 * Test: Network commands fail gracefully when not initialized
 */
static void test_net_commands_without_init(void)
{
    if (!net_is_up()) {
        /* All three should return NET_E_NOT_INIT (#213) */
        int result = net_ping(net_ip4_addr(10, 0, 2, 2), 1, NULL, NULL);
        TEST_ASSERT_EQUAL_INT(NET_E_NOT_INIT, result);

        result = net_set_static_ip(
            net_ip4_addr(10, 0, 2, 15),
            net_ip4_addr(255, 255, 255, 0),
            net_ip4_addr(10, 0, 2, 2)
        );
        TEST_ASSERT_EQUAL_INT(NET_E_NOT_INIT, result);

        result = net_enable_dhcp();
        TEST_ASSERT_EQUAL_INT(NET_E_NOT_INIT, result);
    } else {
        /* Network is up - skip this test */
        TEST_PASS();
    }
}

/* ============================================================================
 * Statistics Tests
 * ============================================================================ */

/*
 * Test: net_get_stats returns sane values and handles NULL safely
 */
static void test_net_get_stats_safety(void)
{
    struct net_stats stats;

    /* Should not crash with valid pointer */
    net_get_stats(&stats);

    /* Sanity: error counts should never exceed packet counts */
    TEST_ASSERT_TRUE(stats.rx_errors <= stats.rx_packets);
    TEST_ASSERT_TRUE(stats.tx_errors <= stats.tx_packets);

    /* Sanity: dropped packets should never exceed received packets */
    TEST_ASSERT_TRUE(stats.rx_dropped <= stats.rx_packets);

    /* rx_no_buffers should be zero in steady state. Bounded sanity
     * check (non-negative is implicit in unsigned) + upper bound to
     * catch runaway counters from a buggy driver re-post path. */
    TEST_ASSERT_TRUE(stats.rx_no_buffers < 1000000);

    /* Should not crash with NULL (just doesn't write) */
    net_get_stats(NULL);
}

/*
 * Test: rx_no_buffers counter is zero under normal init + idle poll.
 *
 * Guards against a regression where the re-post path in recv()
 * starts silently leaking descriptors (which would eventually force
 * net_stats_rx_no_buffers_inc() to fire when the pool is drained).
 * Run this after the live DHCP + ping test_driver_tx so the RX path
 * has seen real traffic.
 */
static void test_net_rx_no_buffers_clean(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    struct net_stats stats;
    net_get_stats(&stats);
    TEST_ASSERT_MESSAGE(stats.rx_no_buffers == 0,
        "rx_no_buffers should be 0 in steady state — driver leaked descriptors?");
}

/*
 * Test: RX-stall watchdog snapshot is NULL-safe.
 *
 * Mirrors test_net_get_stats_safety. A telemetry feed that wraps
 * net_watchdog_get must not crash on a stale / NULL output buffer.
 */
static void test_net_watchdog_get_null_safe(void)
{
    /* Must not crash. There's no return value to check. */
    net_watchdog_get(NULL);
}

/*
 * Test: RX-stall watchdog reports a sane initial state.
 *
 * Before any RX has happened, the watchdog is disarmed (armed=false,
 * alarmed=false), the threshold reads back as the configured value,
 * and pool/heap fields fall inside lwIP's static maxima.
 */
static void test_net_watchdog_initial_state(void)
{
    struct net_watchdog_snapshot snap;
    net_watchdog_get(&snap);

    TEST_ASSERT_MESSAGE(!snap.alarmed,
        "watchdog should not be alarmed at boot");

    TEST_ASSERT_TRUE(snap.stall_threshold_ms >= 100u);
    TEST_ASSERT_TRUE(snap.stall_threshold_ms <= 60u * 1000u);

    /* used <= avail in both cases. Pre-`net_init` lwIP hasn't run
     * memp_init yet so the pointers are NULL and the snapshot reads
     * 0/0; post-init avail mirrors PBUF_POOL_SIZE / MEMP_NUM_TCP_PCB.
     * Either way the invariant holds. */
    TEST_ASSERT_TRUE(snap.pbuf_pool_used <= snap.pbuf_pool_avail);
    TEST_ASSERT_TRUE(snap.tcp_pcb_used <= snap.tcp_pcb_avail);
}

/*
 * Test: net_watchdog_set_threshold_ms clamps and restores correctly.
 *
 * Pinning the runtime knob: 0 -> default, sub-100 ms -> floor, larger
 * values pass through. Restores the default before returning so it
 * doesn't perturb subsequent tests.
 */
static void test_net_watchdog_threshold_clamps(void)
{
    struct net_watchdog_snapshot snap;

    /* Capture default for restoration at end. */
    net_watchdog_get(&snap);
    uint32_t default_ms = snap.stall_threshold_ms;

    /* 0 -> restore default. */
    net_watchdog_set_threshold_ms(0);
    net_watchdog_get(&snap);
    TEST_ASSERT_EQUAL_UINT32(default_ms, snap.stall_threshold_ms);

    /* Small values are clamped to 100 ms minimum. */
    net_watchdog_set_threshold_ms(1);
    net_watchdog_get(&snap);
    TEST_ASSERT_EQUAL_UINT32(100u, snap.stall_threshold_ms);

    /* Large values pass through. */
    net_watchdog_set_threshold_ms(30000u);
    net_watchdog_get(&snap);
    TEST_ASSERT_EQUAL_UINT32(30000u, snap.stall_threshold_ms);

    /* Restore. */
    net_watchdog_set_threshold_ms(0);
}

/*
 * Test: tcp_shell_server_get_stats is NULL-safe.
 *
 * Mirrors test_net_watchdog_get_null_safe. A telemetry feed that
 * wraps the shell-tcp stats getter must not crash on a stale or
 * NULL output buffer.
 */
static void test_tcp_shell_server_get_stats_null_safe(void)
{
    /* Must not crash. There's no return value to check. */
    tcp_shell_server_get_stats(NULL);
}

/*
 * Test: shell-tcp stats report sane values without any sessions.
 *
 * Order-independent: this test runs in whatever sequence the suite
 * runner picks, and the static counters in tcp_shell_server.c
 * persist across tests. The invariants checked here hold for any
 * non-corrupted state — `closed <= opened`, `active == opened - closed`,
 * `peak_active >= active`, and the leak counters are monotonic.
 */
static void test_tcp_shell_server_stats_invariants(void)
{
    struct tcp_shell_server_stats s;
    tcp_shell_server_get_stats(&s);

    TEST_ASSERT_MESSAGE(s.sessions_closed <= s.sessions_opened,
        "closed must never exceed opened");
    TEST_ASSERT_MESSAGE(s.active == s.sessions_opened - s.sessions_closed,
        "active must equal opened - closed");
    TEST_ASSERT_MESSAGE(s.peak_active >= s.active,
        "peak_active must be >= current active");
    /* leak_warnings counts events; each event accumulates a positive
     * delta into total_suspicious_leak_bytes. So total >= warnings *
     * threshold (1024 in default builds). Sanity-check that total is
     * at least 1024 * warnings, allowing for the weakest-warning case. */
    TEST_ASSERT_MESSAGE(
        s.total_suspicious_leak_bytes >= s.leak_warnings * 1024u,
        "total_suspicious_leak_bytes must be >= warnings * threshold");
    /* max delta must be >= last delta when last is positive (max only
     * tracks positive deltas via the same > comparison). */
    if (s.last_session_heap_delta_bytes > 0) {
        TEST_ASSERT_MESSAGE(
            s.max_session_heap_delta_bytes >= s.last_session_heap_delta_bytes,
            "max delta must be >= last positive delta");
    }
}

/*
 * Test: shell_io_tcp_poll defers freeing the slot until the
 * post-close settle window has elapsed (#537).
 *
 * The previous behaviour measured the lwIP heap delta in the same
 * poll cycle as tcp_close, before unacked TCP_WRITE_FLAG_COPY pbufs
 * had a chance to be ACKed and freed — that produced multi-KB false-
 * positive "leak" warnings (#442 closure was incomplete). The fix
 * holds the slot in a "settling" state for TCP_SHELL_CLOSE_SETTLE_MS
 * before measuring + freeing.
 */
static void test_shell_io_tcp_close_settling(void)
{
    int rc = shell_io_tcp_test_run_close_settling();
    TEST_ASSERT_MESSAGE(rc != -1,
        "test_run_close_settling: pool slot allocation failed");
    TEST_ASSERT_MESSAGE(rc != -2,
        "test_run_close_settling: poll freed slot before settle window elapsed");
    TEST_ASSERT_MESSAGE(rc != -3,
        "test_run_close_settling: poll failed to free slot after settle window");
    TEST_ASSERT_EQUAL_INT(0, rc);
}

/*
 * Test: tcp_read_buf drains the rx ring in a single call (#597).
 *
 * Pre-fix, the line-edit loop in shell_read_command read one byte
 * per `read_char` call, costing one spin_lock_irqsave + IRQ-disable
 * cycle per byte. A 32 KB hex `xput chunk` line ate ~32K cycles
 * before any actual processing happened — the dominant cost in
 * #597's per-chunk breakdown. The new tcp_read_buf vtable method
 * drains everything in the ring in ONE lock cycle, so the line-
 * edit loop's per-char work happens against a local prefetch
 * buffer instead of the locked ring.
 *
 * The helper primes the ring with a 58-byte pattern and asserts
 * the read drains all 58 in a single tcp_read_buf call (vs. 58
 * tcp_read_char calls). A regression that re-introduces the per-
 * char overhead would either return 1 (per-char regression) or
 * fail content match (ring-walk bug).
 */
static void test_shell_io_tcp_read_buf_drains_ring(void)
{
    int rc = shell_io_tcp_test_run_read_buf_drains_ring();
    TEST_ASSERT_MESSAGE(rc != -1,
        "test_run_read_buf_drains_ring: pool slot allocation failed");
    TEST_ASSERT_MESSAGE(rc != -2,
        "test_run_read_buf_drains_ring: tcp_read_buf returned wrong "
        "byte count or content");
    TEST_ASSERT_EQUAL_INT(0, rc);
}

/*
 * Test: tcp_read_buf correctly handles a payload that spans the
 * ring-wrap boundary (#597 review follow-up).
 *
 * Pre-tcp_read_buf, multi-byte reads that crossed the wrap point
 * weren't possible (per-char reads always touched one slot at a
 * time). The new helper's two-step copy + the `(rx_tail + want) &
 * MASK` advance are both new code that this test exercises directly.
 * A bug in either copy length or the wrap-around tail update would
 * silently corrupt the assembled buffer or leave rx_tail at the
 * wrong position for the next read.
 */
static void test_shell_io_tcp_read_buf_handles_wrap(void)
{
    int rc = shell_io_tcp_test_run_read_buf_wrap();
    TEST_ASSERT_MESSAGE(rc != -1,
        "test_run_read_buf_wrap: pool slot allocation failed");
    TEST_ASSERT_MESSAGE(rc != -2,
        "test_run_read_buf_wrap: tcp_read_buf wrap path returned wrong "
        "byte count, content, or post-read rx_tail position");
    TEST_ASSERT_EQUAL_INT(0, rc);
}

/*
 * Test: tcp_write_raw_buf IAC-stuffs 0xFF bytes per RFC 854 and
 * doesn't bleed the raw-payload's last-byte-was-CR state into the
 * cooked write path's CR-LF state machine (PR #837 review fix).
 *
 * Pre-stuffing regression: a payload containing 0xFF bytes would
 * reach the host with single 0xFF, and the host's telnet decoder
 * would interpret it as IAC (start-of-command). Pre-CR-bleed
 * regression: a raw payload ending in 0x0D would set tx_prev_was_cr
 * true, causing the next cooked write's leading 0x0A to be silently
 * suppressed.
 */
static void test_shell_io_tcp_write_raw_iac_stuffing(void)
{
    int rc = shell_io_tcp_test_run_write_raw_iac_stuffing();
    TEST_ASSERT_MESSAGE(rc != -1,
        "test_run_write_raw_iac_stuffing: pool slot allocation failed");
    TEST_ASSERT_MESSAGE(rc != -2,
        "test_run_write_raw_iac_stuffing: stuffed bytes don't match "
        "expected pattern (every 0xFF must be doubled, other bytes "
        "pass through unchanged)");
    TEST_ASSERT_MESSAGE(rc != -3,
        "test_run_write_raw_iac_stuffing: tx_prev_was_cr leaked from "
        "raw write path back into cooked CR-LF state machine");
    TEST_ASSERT_EQUAL_INT(0, rc);
}

/*
 * Test: 50-cycle close-path drive must not increment leak_warnings (#537).
 *
 * Field observation summary (2026-05-02 jetson-nano-2 traces): post the
 * deferred-measurement settle work, every clean session close in 16+
 * sequential disconnect cycles registered as a *negative* heap delta
 * (returned more memory than it took at open-time), and `leaks:
 * warnings=0 total=0 bytes` held throughout. The pre-fix late-April
 * state had ~2 of 13 sessions tripping +1300-2000 byte warnings.
 *
 * This test pins that "no false-positive leaks" property into CI by
 * driving `shell_io_tcp_test_run_clean_close_cycle` 50 times back-to-
 * back. Each cycle:
 *   - allocates a pool slot
 *   - snapshots the lwIP heap baseline + per-MEMP-pool baseline
 *   - rewinds the close-settle timer past the 1500 ms window
 *   - drives `shell_io_tcp_poll`, which measures the close-time delta
 *     and routes through `tcp_shell_server_note_session_close`
 *
 * If the close-path bookkeeping ever regresses to the pre-fix state
 * (false-positive leak warnings on clean closes), this test fires
 * immediately rather than surfacing in a 1 GB hardware upload trace.
 *
 * Coverage caveat: cycles never call `tcp_write` against a real pcb,
 * so this test cannot detect leaks in lwIP-side allocation paths
 * (those are caught only by the slm-put.py-driven hardware exerciser
 * in #537's plan). It catches the kernel-side accounting, which is
 * where the late-April leak lived.
 */
static void test_tcp_shell_no_false_leak_over_50_close_cycles(void)
{
    struct tcp_shell_server_stats before;
    tcp_shell_server_get_stats(&before);

    for (int i = 0; i < 50; i++) {
        int rc = shell_io_tcp_test_run_clean_close_cycle();
        TEST_ASSERT_MESSAGE(rc == 0,
            "clean-close cycle must succeed (-1=alloc fail, -2=slot held)");
    }

    struct tcp_shell_server_stats after;
    tcp_shell_server_get_stats(&after);

    /* Each cycle calls both `note_session_open` and (via poll)
     * `note_session_close`, so the open/close counters advance in
     * lock-step. Pairing matters because the `stats_invariants`
     * test asserts `closed <= opened`; an unmatched close would
     * underflow `active = opened - closed` on subsequent reads. */
    TEST_ASSERT_EQUAL_UINT(before.sessions_opened + 50,
                           after.sessions_opened);
    TEST_ASSERT_EQUAL_UINT(before.sessions_closed + 50,
                           after.sessions_closed);

    /* The load-bearing assertion: zero false-positive leak warnings.
     * Pre-deferred-measurement, each cycle would have tripped a
     * warning if `lwip_stats.mem.used` exceeded baseline + 1024 B at
     * measurement time. With the baseline-snapshot fix, delta should
     * round to zero (or slightly negative if other work freed memory
     * mid-test) and leak_warnings stays put. */
    TEST_ASSERT_MESSAGE(after.leak_warnings == before.leak_warnings,
        "50 clean closes must not trip any leak warnings — "
        "regression of the deferred-measurement fix");
}

/*
 * Test: tcp_write_buf bails within the configured wall-clock cap when
 * the drain is wedged (#536).
 *
 * Drives shell_io_tcp_test_run_write_timeout with a 100 ms override
 * so the test doesn't have to wait the production 2 s. The helper
 * allocates a pool slot, primes a tcp_shell_ctx with no pcb (no
 * net_pump drain will fire), pushes more bytes than the ring can
 * hold, and asserts that tcp_write_buf returned with the session
 * marked degraded + closed and elapsed time inside [override, +1 s].
 */
static void test_shell_io_tcp_write_buf_timeout(void)
{
    int rc = shell_io_tcp_test_run_write_timeout(100);
    TEST_ASSERT_MESSAGE(rc != -1,
        "test_run_write_timeout: pool slot allocation failed");
    TEST_ASSERT_MESSAGE(rc == 0,
        "test_run_write_timeout: tcp_write_buf did not respect the cap");
}

/*
 * Test: note_session_open + note_session_close move the counters as
 * advertised. Captures stats before, calls open + close with a known
 * delta, captures stats after, asserts deltas. Order-independent.
 *
 * Uses a delta below the leak threshold (256 < 1024) to avoid
 * tripping the WARN — we don't want test runs to spam serial.
 */
static void test_tcp_shell_server_note_session_pair(void)
{
    struct tcp_shell_server_stats before;
    tcp_shell_server_get_stats(&before);

    tcp_shell_server_note_session_open(0xDEADBEEFu);
    tcp_shell_server_note_session_close(0xDEADBEEFu, 256, NULL, NULL);

    struct tcp_shell_server_stats after;
    tcp_shell_server_get_stats(&after);

    TEST_ASSERT_MESSAGE(after.sessions_opened == before.sessions_opened + 1,
        "open hook must increment sessions_opened");
    TEST_ASSERT_MESSAGE(after.sessions_closed == before.sessions_closed + 1,
        "close hook must increment sessions_closed");
    /* active should be unchanged after the matched pair. */
    TEST_ASSERT_MESSAGE(after.active == before.active,
        "active should be unchanged after open+close pair");
    /* last_session_heap_delta should reflect our 256 input. */
    TEST_ASSERT_MESSAGE(after.last_session_heap_delta_bytes == 256,
        "last delta should be the value passed to note_session_close");
    /* No leak warning at delta=256 (below 1024 threshold). */
    TEST_ASSERT_MESSAGE(after.leak_warnings == before.leak_warnings,
        "leak_warnings must not trip at delta below threshold");
}

/*
 * Test: Statistics start at zero
 */
static void test_net_stats_initial_values(void)
{
    struct net_stats stats;
    net_get_stats(&stats);

    /* If network not used, all stats should be zero */
    /* We can't guarantee this if network was used, so just verify reasonable values */
    TEST_ASSERT_TRUE(stats.rx_packets <= 1000000);  /* Sanity check */
    TEST_ASSERT_TRUE(stats.tx_packets <= 1000000);
    TEST_ASSERT_TRUE(stats.rx_errors <= stats.rx_packets);
    TEST_ASSERT_TRUE(stats.tx_errors <= stats.tx_packets);
}

/* ============================================================================
 * Virtqueue Descriptor Ring Tests (DRV-H2)
 *
 * These exercise virtqueue_add_buf / virtqueue_get_buf against a synthetic
 * virtqueue built from static storage (no MMIO, no device). The goal is to
 * catch regressions in descriptor-ring bookkeeping, wrap-around handling,
 * and the cache-maintenance calls added for DRV-H2. On QEMU ARM64 the
 * cache helpers resolve to a dmb, so these tests also verify that the
 * barrier calls do not corrupt the ring state.
 *
 * These tests link against the MMIO driver's virtqueue functions, so they
 * are only compiled for PLATFORM_QEMU_VIRT.
 * ============================================================================ */

#if defined(PLATFORM_QEMU_VIRT)

#define TVQ_SIZE 16

static struct virtq_desc tvq_desc[TVQ_SIZE];

/*
 * avail/used storage is sized for TVQ_SIZE entries plus the flags/idx header.
 * The structs use flexible array members so we back them with a byte buffer.
 */
static uint8_t tvq_avail_storage[4 + TVQ_SIZE * sizeof(uint16_t) + 2];
static uint8_t tvq_used_storage[4 + TVQ_SIZE * sizeof(struct virtq_used_elem) + 2];

static uint8_t tvq_payload_a[64];
static uint8_t tvq_payload_b[64];

/* Build a synthetic virtqueue that looks like what virtqueue_init produces. */
static void tvq_reset(struct virtqueue *vq)
{
    memset(tvq_desc, 0, sizeof(tvq_desc));
    memset(tvq_avail_storage, 0, sizeof(tvq_avail_storage));
    memset(tvq_used_storage, 0, sizeof(tvq_used_storage));

    vq->index = 0;
    vq->size = TVQ_SIZE;
    vq->regs = NULL;          /* No kick in these tests. */
    vq->desc = tvq_desc;
    vq->avail = (struct virtq_avail *)tvq_avail_storage;
    vq->used = (struct virtq_used *)tvq_used_storage;

    vq->free_head = 0;
    vq->num_free = TVQ_SIZE;
    vq->last_used_idx = 0;
    for (uint16_t i = 0; i < TVQ_SIZE - 1; i++) {
        vq->desc[i].next = i + 1;
    }
}

/*
 * Test: add_buf populates the descriptor, inserts the index into the avail
 * ring, advances avail->idx, and returns the allocated descriptor index.
 */
static void test_virtqueue_add_buf_basic(void)
{
    struct virtqueue vq;
    tvq_reset(&vq);

    int idx = virtqueue_add_buf(&vq, tvq_payload_a, sizeof(tvq_payload_a),
                                true /* device writes */);

    TEST_ASSERT_EQUAL_INT(0, idx);
    TEST_ASSERT_EQUAL_UINT64((uintptr_t)tvq_payload_a, vq.desc[0].addr);
    TEST_ASSERT_EQUAL_UINT32(sizeof(tvq_payload_a), vq.desc[0].len);
    TEST_ASSERT_EQUAL_UINT16(VIRTQ_DESC_F_WRITE, vq.desc[0].flags);
    TEST_ASSERT_EQUAL_UINT16(0, vq.avail->ring[0]);
    TEST_ASSERT_EQUAL_UINT16(1, vq.avail->idx);
    TEST_ASSERT_EQUAL_UINT16(TVQ_SIZE - 1, vq.num_free);
}

/*
 * Test: add_buf with write=false sets no flags (driver-owned read buffer).
 */
static void test_virtqueue_add_buf_read_only(void)
{
    struct virtqueue vq;
    tvq_reset(&vq);

    int idx = virtqueue_add_buf(&vq, tvq_payload_a, 32, false);

    TEST_ASSERT_EQUAL_INT(0, idx);
    TEST_ASSERT_EQUAL_UINT16(0, vq.desc[0].flags);
}

/*
 * Test: add_buf fills the ring, then returns -1 when descriptors exhausted.
 */
static void test_virtqueue_add_buf_exhaustion(void)
{
    struct virtqueue vq;
    tvq_reset(&vq);

    for (int i = 0; i < TVQ_SIZE; i++) {
        int idx = virtqueue_add_buf(&vq, tvq_payload_a, 16, true);
        TEST_ASSERT_TRUE(idx >= 0);
    }

    /* Next add must fail — no free descriptors. */
    int idx = virtqueue_add_buf(&vq, tvq_payload_a, 16, true);
    TEST_ASSERT_EQUAL_INT(-1, idx);
    TEST_ASSERT_EQUAL_UINT16(0, vq.num_free);
    TEST_ASSERT_EQUAL_UINT16(TVQ_SIZE, vq.avail->idx);
}

/*
 * Test: avail->idx counts monotonically past vq.size without wrapping
 * (wrapping happens at the ring slot, not at avail->idx itself).
 */
static void test_virtqueue_avail_idx_beyond_size(void)
{
    struct virtqueue vq;
    tvq_reset(&vq);

    /* Add one, free one, repeat — avail->idx grows past TVQ_SIZE. */
    for (int i = 0; i < TVQ_SIZE + 5; i++) {
        int idx = virtqueue_add_buf(&vq, tvq_payload_a, 16, true);
        TEST_ASSERT_TRUE(idx >= 0);

        /* Simulate the device returning this descriptor via the used ring. */
        uint16_t used_pos = (uint16_t)(i % TVQ_SIZE);
        vq.used->ring[used_pos].id = (uint32_t)idx;
        vq.used->ring[used_pos].len = 16;
        vq.used->idx++;

        uint32_t rx_len = 0;
        int got = virtqueue_get_buf(&vq, &rx_len);
        TEST_ASSERT_EQUAL_INT(idx, got);
        TEST_ASSERT_EQUAL_UINT32(16, rx_len);
    }

    /* avail->idx should keep climbing; ring slot is the modular index. */
    TEST_ASSERT_EQUAL_UINT16(TVQ_SIZE + 5, vq.avail->idx);
    TEST_ASSERT_EQUAL_UINT16(TVQ_SIZE, vq.num_free);
}

/*
 * Test: get_buf returns -1 when used->idx has not advanced.
 */
static void test_virtqueue_get_buf_empty(void)
{
    struct virtqueue vq;
    tvq_reset(&vq);

    uint32_t len = 0xDEADBEEF;
    int ret = virtqueue_get_buf(&vq, &len);
    TEST_ASSERT_EQUAL_INT(-1, ret);
    TEST_ASSERT_EQUAL_UINT32(0xDEADBEEF, len);  /* Must not clobber */
}

/*
 * Test: get_buf reads the used-ring entry the device wrote and returns
 * its descriptor index and length.
 */
static void test_virtqueue_get_buf_returns_device_len(void)
{
    struct virtqueue vq;
    tvq_reset(&vq);

    int desc_idx = virtqueue_add_buf(&vq, tvq_payload_a, 64, true);
    TEST_ASSERT_TRUE(desc_idx >= 0);

    /* Device writes 42 bytes and publishes the used entry. */
    vq.used->ring[0].id = (uint32_t)desc_idx;
    vq.used->ring[0].len = 42;
    vq.used->idx = 1;

    uint32_t rx_len = 0;
    int got = virtqueue_get_buf(&vq, &rx_len);
    TEST_ASSERT_EQUAL_INT(desc_idx, got);
    TEST_ASSERT_EQUAL_UINT32(42, rx_len);
    TEST_ASSERT_EQUAL_UINT16(TVQ_SIZE, vq.num_free);  /* Descriptor freed. */
}

/*
 * Test: Two concurrent in-flight buffers — add_buf increments avail->idx
 * to 2, each has a unique descriptor slot.
 */
static void test_virtqueue_add_two_distinct_buffers(void)
{
    struct virtqueue vq;
    tvq_reset(&vq);

    int idx_a = virtqueue_add_buf(&vq, tvq_payload_a, 16, true);
    int idx_b = virtqueue_add_buf(&vq, tvq_payload_b, 32, true);

    TEST_ASSERT_TRUE(idx_a >= 0);
    TEST_ASSERT_TRUE(idx_b >= 0);
    TEST_ASSERT_NOT_EQUAL(idx_a, idx_b);
    TEST_ASSERT_EQUAL_UINT64((uintptr_t)tvq_payload_a, vq.desc[idx_a].addr);
    TEST_ASSERT_EQUAL_UINT64((uintptr_t)tvq_payload_b, vq.desc[idx_b].addr);
    TEST_ASSERT_EQUAL_UINT32(16, vq.desc[idx_a].len);
    TEST_ASSERT_EQUAL_UINT32(32, vq.desc[idx_b].len);
    TEST_ASSERT_EQUAL_UINT16(2, vq.avail->idx);
    TEST_ASSERT_EQUAL_UINT16(TVQ_SIZE - 2, vq.num_free);
}

#endif /* PLATFORM_QEMU_VIRT — virtqueue tests */

/* ============================================================================
 * Live Driver Integration Tests
 *
 * These tests exercise the full net_init() path against the live VirtIO-Net
 * device QEMU exposes. They are the no-hardware equivalent of running
 * `net init && ifconfig && ping 10.0.2.2` in the shell — they prove that
 * the registered driver, the lwIP netif adapter, and the configured QEMU
 * netdev all line up. Skipped automatically when no network device is
 * present (e.g. someone running the test kernel in QEMU with -nic none).
 * ============================================================================ */

#include "net_driver.h"
#include "test_wait.h"
#include "arch/sys_arch.h"  /* sys_now() for DHCP timeout polling */
#include "lwip/stats.h"     /* MEMP_PBUF_POOL peak tracking for #581 regression test */
#include "lwip/tcp.h"       /* #1415 loopback probes */
#include "lwip/priv/tcp_priv.h"  /* tcp_listen_pcbs (#1415) */
#include "../include/iperf3d.h"
#if defined(NET_SSHD)
#include "../include/task.h"         /* task_sleep_ms */
#include "../net/ssh/sshd.h"
#include "../net/ssh/sshd_test.h"
#endif
extern void net_test_force_boot_deferred_dhcp(void);
extern void net_test_force_boot_deferred_dhcp_if(int idx);
extern void net_test_force_dhcp_start_fail(void);
#if defined(PLATFORM_QEMU_VIRT)
#include "../include/virtio_net.h"  /* virtio_net_get_irq_count (ARM64 MMIO) */
#include "../include/virtio.h"      /* VIRTIO_DEVICE_IRQ */
#include "../include/gic.h"         /* gic_lookup_handler */
#include "../include/spinlock.h"    /* irq_save / irq_restore */
#endif

#if defined(PLATFORM_X86_64)
#include "../include/virtio_net_pci.h"  /* accessors + handler */
#include "../include/pci.h"             /* #1564 high BAR */
#endif

static const struct net_driver *link_test_base_driver;
static bool link_test_force_up;

static int link_test_driver_init(void)
{
    if (link_test_base_driver && link_test_base_driver->init) {
        return link_test_base_driver->init();
    }
    return NET_OK;
}

static int link_test_driver_send(const void *buf, size_t len)
{
    return link_test_base_driver->send(buf, len);
}

static int link_test_driver_recv(void *buf, size_t max_len)
{
    return link_test_base_driver->recv(buf, max_len);
}

static void link_test_driver_get_mac(uint8_t mac[6])
{
    link_test_base_driver->get_mac(mac);
}

static bool link_test_driver_link_status(void)
{
    return link_test_force_up;
}

static void link_test_driver_tx_reap(void)
{
    if (link_test_base_driver->tx_reap) {
        link_test_base_driver->tx_reap();
    }
}

/* Not const: link_test_install copies the wrapped driver's interface
 * class into .iface, so the wrapper replaces that driver in its own slot.
 * With .iface left at 0 (NET_IF_ETH) on a board whose primary interface
 * is usb0 (jetson-nano-2: CDC-ECM links up before the RTL8168), the
 * wrapper went into the eth0 slot around the CDC-ECM driver, and
 * link_test_restore put CDC-ECM back in the usb0 slot and cleared the
 * base, leaving eth0 on a wrapper with a NULL base: the next net_poll
 * read NULL->tx_reap (data abort at 0x30, #1347). */
static struct net_driver link_test_driver = {
    .name = "test-link-wrapper",
    .init = link_test_driver_init,
    .send = link_test_driver_send,
    .recv = link_test_driver_recv,
    .get_mac = link_test_driver_get_mac,
    .link_status = link_test_driver_link_status,
    .tx_reap = link_test_driver_tx_reap,
};

static void link_test_install(bool link_up)
{
    /* A wrapper left installed by a test that failed before its restore
     * is put back by tearDown (test_net_teardown_reclaim); never wrap the
     * wrapper itself. */
    TEST_ASSERT_NULL(link_test_base_driver);
    link_test_base_driver = net_get_driver();
    TEST_ASSERT_NOT_NULL(link_test_base_driver);
    link_test_driver.iface = link_test_base_driver->iface;
    link_test_driver.tx_depth = link_test_base_driver->tx_depth;
    link_test_force_up = link_up;
    net_register_driver(&link_test_driver);
}

static void link_test_set(bool link_up)
{
    link_test_force_up = link_up;
}

static void link_test_restore(void)
{
    TEST_ASSERT_NOT_NULL(link_test_base_driver);
    net_register_driver(link_test_base_driver);
    link_test_base_driver = NULL;
}

/* Called from the global tearDown (test_integration.c) after every test:
 * a test that installs the link-test wrapper and then fails an assertion
 * returns before link_test_restore, which would leave the wrapper in the
 * driver slot for every later test. Put the real driver back. */
void test_net_teardown_reclaim(void)
{
    if (link_test_base_driver != NULL) {
        net_register_driver(link_test_base_driver);
        link_test_base_driver = NULL;
    }
    /* The DHCP timeout, likewise: tests set 0, 5 or 20 ms and restore it
     * on their last line, which a failed assertion skips. On
     * jetson-nano-2 a 0 ms timeout left that way made later DHCP requests
     * (test_netif_multi, the network requirement) fall back to static
     * within milliseconds. The first tearDown of the run, before any
     * network test, records the boot default. */
    static bool have_default_timeout;
    static uint32_t default_timeout_ms;
    if (!have_default_timeout) {
        default_timeout_ms = net_get_dhcp_timeout_ms();
        have_default_timeout = true;
    } else if (net_get_dhcp_timeout_ms() != default_timeout_ms) {
        net_set_dhcp_timeout_ms(default_timeout_ms);
    }
}

/*
 * Test: a network driver was registered during platform init.
 *
 * Verifies the platform-init path in main.c calls
 * virtio_net_register() (QEMU_VIRT) or virtio_net_pci_register() (X86_64).
 */
static void test_net_driver_registered(void)
{
    const struct net_driver *drv = net_get_driver();
    TEST_ASSERT_NOT_NULL(drv);
    TEST_ASSERT_NOT_NULL(drv->name);
    TEST_ASSERT_NOT_NULL(drv->init);
    TEST_ASSERT_NOT_NULL(drv->send);
    TEST_ASSERT_NOT_NULL(drv->recv);
    TEST_ASSERT_NOT_NULL(drv->get_mac);
    TEST_ASSERT_NOT_NULL(drv->link_status);
    /* #1388: the burst test sizes itself from this. */
    TEST_ASSERT_TRUE(drv->tx_depth > 0);
}

/*
 * Test: net_init() brings the driver up and configures the netif.
 *
 * On QEMU with virtio-net attached, this should succeed: the driver
 * probes the device, negotiates features, sets up virtqueues, and the
 * lwIP netif comes up with the default 10.0.2.15 address.
 *
 * If no NIC driver registered (no -netdev / -device on the QEMU command
 * line, so virtio-net found nothing) the test skips with that reason; a
 * registered driver whose init fails is a failure (#1347).
 */
static void test_net_init_live(void)
{
    if (net_is_up()) {
        TEST_PASS();  /* Already initialized by a previous test run */
        return;
    }

    int ret = net_init();
    if (ret != 0) {
        /* #1347: a skip only when no NIC driver registered at all; with
         * one registered (virtio-net, MACB, RTL8168, CDC-ECM) a failed
         * init is the failure itself, not a missing device. */
        if (net_get_driver() == NULL && net_get_driver_class(NET_IF_ETH) == NULL &&
            net_get_driver_class(NET_IF_USB) == NULL) {
            TEST_IGNORE_MESSAGE("no NIC driver on this platform");
            return;
        }
        /* Every driver that failed reported no link at init (macb's PHY
         * auto-negotiation timed out, no cable or switch port down):
         * the board has a NIC but no carrier, a named skip. Any other
         * init failure falls through to the failure below. */
        if (ret == NET_E_LINK_DOWN) {
            TEST_IGNORE_MESSAGE("NIC present, no link at init: no carrier (cable or switch port)");
            return;
        }
        static char msg[96];
        uart_snprintf(msg, sizeof(msg), "net_init failed with a NIC driver registered: %d (%s)",
                      ret, net_strerror(ret));
        TEST_FAIL_MESSAGE(msg);
        return;
    }

    /* #1347: a real NIC reports carrier some time after net_init opens
     * it (Jetson eth0 about 3 s after the RTL8168 opens). QEMU's
     * virtio-net is up at once. Poll the stack until some interface has
     * a link, so the live tests after this one run instead of skipping,
     * and fail by name if none comes up. */
    uint32_t link_start = sys_now();
    while (!net_is_up() && (sys_now() - link_start) < NET_LIVE_LINK_WAIT_MS) {
        net_poll();
    }
    TEST_ASSERT_TRUE_MESSAGE(net_is_up(), "net_init succeeded but no interface reported a link within 10 s");

    /* The interface the no-index calls act on, read once so the checks
     * below all look at the same one (#1384). */
    int idx = net_primary_iface();
    TEST_ASSERT_TRUE(idx >= 0);
    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info_if(idx, &info));

    /* MAC address must be non-zero (driver should have read it from
     * the device's config space, or fallen back to a locally-administered
     * address). */
    bool any_nonzero = false;
    for (int i = 0; i < 6; i++) {
        if (info.mac[i] != 0) { any_nonzero = true; break; }
    }
    TEST_ASSERT_MESSAGE(any_nonzero, "MAC address should be non-zero after init");

    /* Right after init the interface holds either the address the stack
     * configured for it (its static fallback: 10.0.2.15 for the first
     * interface, 0.0.0.0 for usb0 waiting for DHCP) or a DHCP lease that
     * already arrived. Asked of the stack, not assumed (#1384: on
     * jetson-nano-2 the primary is usb0, not QEMU's eth0). */
    uint32_t fallback = 0;
    TEST_ASSERT_EQUAL_INT(0, net_get_static_fallback_if(idx, &fallback));
    bool leased = info.dhcp_status == NET_DHCP_BOUND && info.ip_addr != 0;
    TEST_ASSERT_MESSAGE(info.ip_addr == fallback || leased,
        "primary interface holds neither its configured address nor a DHCP lease");
    /* No address at all is acceptable only while DHCP is still asking
     * for one; otherwise 0.0.0.0 == 0.0.0.0 would pass with nothing
     * configured. */
    if (info.ip_addr == 0) {
        TEST_ASSERT_MESSAGE(info.dhcp_status == NET_DHCP_PENDING,
            "primary interface has no address and no DHCP request in progress");
    }
#if defined(PLATFORM_QEMU_VIRT) || defined(PLATFORM_X86_64)
    /* QEMU user-mode networking: one NIC, 10.0.2.15 static and leased. */
    TEST_ASSERT_EQUAL_HEX32(net_ip4_addr(10, 0, 2, 15), info.ip_addr);
#endif

    /* net_is_up() above means some interface has a link; the primary is
     * chosen among linked interfaces once any has one. */
    TEST_ASSERT_TRUE(info.link_up);
}

/*
 * Test: net_poll() runs without crashing after init.
 *
 * Polls the registered driver's recv path and lwIP timers. With no
 * traffic on the wire there should be no packets, but the call must
 * not fault — this catches NULL-deref bugs in the receive loop, lwIP
 * timer callbacks, and the netif input chain.
 */
static void test_net_poll_after_init(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    /* Poll a few times — exercises virtqueue empty path + lwIP timers */
    for (int i = 0; i < 16; i++) {
        net_poll();
    }
    TEST_PASS();
}

/*
 * Test: auto-DHCP starts during net_init when NET_DHCP_AT_BOOT is set
 * (issue #197).
 *
 * After net_init(), the dhcp_enabled flag should be true and
 * dhcp_status should be PENDING (not enough poll iterations yet for
 * a bind) or BOUND (if QEMU's SLIRP answered the DISCOVER immediately,
 * which it often does). If the flag is OFF at build time, status is
 * DISABLED and dhcp_enabled is false.
 */
static void test_net_auto_dhcp_at_boot(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    struct net_info info;
    TEST_ASSERT_EQUAL_INT(0, net_get_info(&info));

#if defined(NET_DHCP_AT_BOOT)
    TEST_ASSERT_MESSAGE(info.dhcp_enabled,
        "NET_DHCP_AT_BOOT=ON: dhcp_enabled should be true after net_init");
    TEST_ASSERT_MESSAGE(
        info.dhcp_status == NET_DHCP_PENDING ||
        info.dhcp_status == NET_DHCP_BOUND,
        "NET_DHCP_AT_BOOT=ON: dhcp_status should be PENDING or BOUND");
#else
    TEST_ASSERT_MESSAGE(!info.dhcp_enabled,
        "NET_DHCP_AT_BOOT=OFF: dhcp_enabled should be false");
    TEST_ASSERT_EQUAL_INT(NET_DHCP_DISABLED, info.dhcp_status);
#endif
}

/*
 * Test: DHCP binds an address under QEMU SLIRP.
 *
 * QEMU user-mode networking includes a built-in DHCP server at
 * 10.0.2.2 that hands out 10.0.2.15 by default. After enough poll
 * iterations to complete the DISCOVER/OFFER/REQUEST/ACK handshake,
 * dhcp_status should transition from PENDING to BOUND. We poll for
 * up to 2 seconds (net_poll drives lwIP timers and the driver recv).
 *
 * Skipped if DHCP wasn't auto-started at boot.
 */
static void test_net_dhcp_binds(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    struct net_info info;
    net_get_info(&info);
    if (!info.dhcp_enabled) {
        TEST_IGNORE_MESSAGE("DHCP not enabled (NET_DHCP_AT_BOOT=OFF)");
        return;
    }

    /* Poll for up to 2 seconds waiting for a bind. Using elapsed time
     * rather than absolute compare avoids uint32_t wrap issues. */
    uint32_t start = sys_now();
    while ((sys_now() - start) < 2000) {
        net_poll();
        net_get_info(&info);
        if (info.dhcp_status == NET_DHCP_BOUND) {
            break;
        }
    }

    if (info.dhcp_status != NET_DHCP_BOUND) {
        TEST_IGNORE_MESSAGE("DHCP did not bind within 2s "
                            "(QEMU SLIRP may not be active)");
        return;
    }

    /* Assert the lease is non-zero — the lease address is network-
     * specific (10.0.2.15 under QEMU SLIRP, a real lab-subnet lease
     * on Pi 5 / MACB), so a zero-value IP is the only platform-
     * independent failure signal we can check here. */
    TEST_ASSERT_MESSAGE(info.ip_addr != 0,
        "DHCP bound but IP address is 0 — lease never populated info.ip_addr");
}

/*
 * Test: DHCP bind status callback fires when an address is acquired
 * (issue #201).
 *
 * The netif status callback installed by slm_netif_init() is supposed
 * to log "DHCP bound: ..." on the false→true transition of
 * dhcp_supplied_address(). We can't capture log output from Unity, so
 * net_get_dhcp_bind_count() exposes a counter; this test asserts it
 * advanced during the live DHCP test. Runs *after* test_net_dhcp_binds
 * (which drives the netif to BOUND via QEMU SLIRP).
 *
 * Skipped if DHCP didn't actually bind (e.g. no SLIRP) — binding is
 * the precondition, and test_net_dhcp_binds already covers the
 * "did bind" assertion itself.
 */
static void test_net_dhcp_bind_notification(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    struct net_info info;
    net_get_info(&info);
    if (info.dhcp_status != NET_DHCP_BOUND) {
        TEST_IGNORE_MESSAGE("DHCP not bound — precondition for notify test");
        return;
    }

    /* At least one BOUND transition must have been recorded. If zero,
     * the status callback didn't fire — regression in slm_netif_init's
     * netif_set_status_callback() registration. */
    uint32_t binds = net_get_dhcp_bind_count();
    TEST_ASSERT_MESSAGE(binds >= 1,
        "DHCP bind-count should be >=1 after BOUND (#201 status callback)");
}

/*
 * The DHCP-fallback tests below act on one interface for their whole run
 * and use that interface's own address (#1385-#1387). They used to set
 * QEMU's 10.0.2.15 on whatever the primary interface was and read the
 * primary back: on jetson-nano-2 that replaced usb0's lab address, and
 * the primary can move to the other NIC when a test drops the wrapped
 * link, so the reads looked at a different interface than the writes.
 *
 * begin: pin the primary interface, record its state and pick the static
 * address to use (its current address, so the board stays reachable, or
 * TEST-NET-1, RFC 5737, if it has none). end: leave it static at that
 * address and, if it had no address and DHCP was running, restart DHCP.
 */
struct dhcp_test_iface {
    int idx;
    struct net_info orig;
    uint32_t ip, nm, gw;
};

static bool dhcp_test_begin(struct dhcp_test_iface *t)
{
    t->idx = net_primary_iface();
    if (t->idx < 0 || net_get_info_if(t->idx, &t->orig) != 0) {
        return false;
    }
    if (t->orig.ip_addr != 0) {
        t->ip = t->orig.ip_addr;
        t->nm = t->orig.netmask;
        t->gw = t->orig.gateway;
    } else {
        t->ip = net_ip4_addr(192, 0, 2, 10);
        t->nm = net_ip4_addr(255, 255, 255, 0);
        t->gw = net_ip4_addr(192, 0, 2, 1);
    }
    return true;
}

static void dhcp_test_end(const struct dhcp_test_iface *t)
{
    if (t->orig.ip_addr == 0) {
        net_set_static_ip_if(t->idx, 0, 0, 0);
        if (t->orig.dhcp_enabled) {
            net_enable_dhcp_if(t->idx);
        }
        return;
    }
    net_set_static_ip_if(t->idx, t->ip, t->nm, t->gw);
}

/*
 * Test: a DHCP timeout falls back to the static address last set on the
 * interface, not the attach-time placeholder (#1385); clearing the
 * address keeps that fallback.
 */
static void test_net_dhcp_fallback_uses_last_static_address(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    struct dhcp_test_iface t;
    TEST_ASSERT_TRUE(dhcp_test_begin(&t));
    uint32_t saved_timeout = net_get_dhcp_timeout_ms();

    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(t.idx, t.ip, t.nm, t.gw));
    uint32_t fb = 0;
    TEST_ASSERT_EQUAL_INT(0, net_get_static_fallback_if(t.idx, &fb));
    bool fallback_follows = fb == t.ip;

    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(t.idx, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(0, net_get_static_fallback_if(t.idx, &fb));
    bool kept_on_clear = fb == t.ip;

    net_set_dhcp_timeout_ms(0);
    int en_rc = net_enable_dhcp_if(t.idx);
    net_dhcp_check_timeout();
    struct net_info info;
    int info_rc = net_get_info_if(t.idx, &info);
    net_set_dhcp_timeout_ms(saved_timeout);
    dhcp_test_end(&t);

    TEST_ASSERT_TRUE_MESSAGE(fallback_follows,
        "net_set_static_ip_if should make its address the DHCP fallback");
    TEST_ASSERT_TRUE_MESSAGE(kept_on_clear,
        "clearing the address should keep the last configured fallback");
    TEST_ASSERT_EQUAL_INT(0, en_rc);
    TEST_ASSERT_EQUAL_INT(0, info_rc);
    TEST_ASSERT_EQUAL_INT(NET_DHCP_FAILED, info.dhcp_status);
    TEST_ASSERT_EQUAL_HEX32(t.ip, info.ip_addr);
}

/*
 * Test: DHCP fallback restores static IP when no server answers
 * (issue #197, auto-DHCP fallback path).
 *
 * Can't force SLIRP to not answer, so this exercises the fallback
 * logic with a different approach: call net_set_dhcp_timeout_ms(1)
 * to shrink the timeout below the polling cadence, then re-enable
 * DHCP. The first net_poll() after reaches the timeout check before
 * lwIP has a chance to bind, so dhcp_status transitions to
 * NET_DHCP_FAILED and the static 10.0.2.15 is restored.
 *
 * After the test, the timeout is restored to the default so
 * subsequent tests aren't affected.
 */
static void test_net_dhcp_fallback(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    struct dhcp_test_iface t;
    TEST_ASSERT_TRUE(dhcp_test_begin(&t));

    /* Save the current timeout to restore at end */
    uint32_t saved_timeout = net_get_dhcp_timeout_ms();

    /* Reset to static IP first — this stops any in-progress DHCP so
     * the re-enable below has fresh state. net_set_static_ip_if also
     * clears the netif's DHCP binding, so dhcp_supplied_address()
     * returns false on the next poll. */
    int ret = net_set_static_ip_if(t.idx, t.ip, t.nm, t.gw);
    TEST_ASSERT_EQUAL_INT(0, ret);

    /* Re-enable DHCP with a 0 ms timeout — the fallback check will
     * fire immediately on the next call, before SLIRP has any chance
     * to respond. Avoids the recv → OFFER → bind race that makes
     * millisecond timeouts non-deterministic in CI. */
    net_set_dhcp_timeout_ms(0);
    ret = net_enable_dhcp_if(t.idx);

    /* Direct call — bypasses net_poll()'s recv path so SLIRP can't
     * bind DHCP before the timeout check runs. */
    int fired = net_dhcp_check_timeout();

    struct net_info info;
    int info_rc = net_get_info_if(t.idx, &info);

    /* Restore before asserting, so a failure leaves no 0 ms timeout or
     * test address behind for the tests after it. */
    net_set_dhcp_timeout_ms(saved_timeout);
    dhcp_test_end(&t);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_MESSAGE(fired == 1,
        "net_dhcp_check_timeout should fire fallback with 0 ms timeout");
    TEST_ASSERT_EQUAL_INT(0, info_rc);
    TEST_ASSERT_MESSAGE(info.dhcp_status == NET_DHCP_FAILED,
        "fallback should transition dhcp_status to NET_DHCP_FAILED");
    TEST_ASSERT_MESSAGE(!info.dhcp_enabled,
        "dhcp_enabled should be cleared after fallback");
    TEST_ASSERT_MESSAGE(info.ip_addr == t.ip,
        "fallback should restore the original static IP");
}

/*
 * Test: the link-test wrapper replaces the wrapped driver in that
 * driver's own interface slot, and restore puts it back there (#1347).
 * On jetson-nano-2 the primary interface is usb0; a wrapper registered
 * into the eth0 slot left eth0 on a wrapper with a NULL base after
 * restore, and the next net_poll faulted. With one ETH NIC (QEMU) the
 * slots coincide, so this guards the multi-NIC boards.
 */
static void test_net_link_wrapper_uses_wrapped_slot(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    const struct net_driver *base = net_get_driver();
    TEST_ASSERT_NOT_NULL(base);
    enum net_if_class cls = base->iface;

    link_test_install(true);
    TEST_ASSERT_EQUAL_PTR(&link_test_driver, net_get_driver_class(cls));
    for (int i = 0; i < NET_IF_COUNT; i++) {
        if (i != (int)cls) {
            TEST_ASSERT_TRUE(net_get_driver_class((enum net_if_class)i) != &link_test_driver);
        }
    }
    link_test_restore();

    TEST_ASSERT_EQUAL_PTR(base, net_get_driver_class(cls));
    for (int i = 0; i < NET_IF_COUNT; i++) {
        TEST_ASSERT_TRUE(net_get_driver_class((enum net_if_class)i) != &link_test_driver);
    }
    net_poll();
}

/*
 * Test: a manual DHCP request made while the link is down stays
 * pending until the client can actually start, rather than burning
 * its timeout budget before link-ready.
 */
static void test_net_dhcp_fallback_while_link_down(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    /* Pinned before the link drops: with the wrapped link down the
     * primary moves to the other NIC on a two-NIC board (#1386). */
    struct dhcp_test_iface t;
    TEST_ASSERT_TRUE(dhcp_test_begin(&t));
    uint32_t saved_timeout = net_get_dhcp_timeout_ms();

    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(t.idx, t.ip, t.nm, t.gw));

    link_test_install(false);
    net_poll();

    net_set_dhcp_timeout_ms(20);
    int en_rc = net_enable_dhcp_if(t.idx);
    int fired1 = net_dhcp_check_timeout();

    struct net_info down;
    int down_rc = net_get_info_if(t.idx, &down);

    extern void sleep_ms(uint32_t ms);
    sleep_ms(30);
    int fired2 = net_dhcp_check_timeout();

    link_test_set(true);
    net_poll();
    int fired3 = net_dhcp_check_timeout();

    struct net_info up;
    int up_rc = net_get_info_if(t.idx, &up);

    link_test_restore();
    net_poll();
    net_set_dhcp_timeout_ms(saved_timeout);
    dhcp_test_end(&t);

    TEST_ASSERT_EQUAL_INT(0, en_rc);
    TEST_ASSERT_EQUAL_INT(0, fired1);
    TEST_ASSERT_EQUAL_INT(0, down_rc);
    TEST_ASSERT_EQUAL_INT(NET_DHCP_PENDING, down.dhcp_status);
    TEST_ASSERT_TRUE(down.dhcp_enabled);
    TEST_ASSERT_EQUAL_HEX32(t.ip, down.ip_addr);
    TEST_ASSERT_EQUAL_INT(0, fired2);
    TEST_ASSERT_EQUAL_INT(0, fired3);
    TEST_ASSERT_EQUAL_INT(0, up_rc);
    TEST_ASSERT_NOT_EQUAL(NET_DHCP_FAILED, up.dhcp_status);
    TEST_ASSERT_TRUE(up.dhcp_enabled);
}

/*
 * Test: issuing a duplicate manual DHCP request while discovery is
 * already running must not disable the existing timeout budget.
 */
static void test_net_dhcp_duplicate_request_preserves_timeout(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    struct dhcp_test_iface t;
    TEST_ASSERT_TRUE(dhcp_test_begin(&t));
    uint32_t saved_timeout = net_get_dhcp_timeout_ms();

    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(t.idx, t.ip, t.nm, t.gw));

    /* Immediate timeout so the direct fallback check stays
     * deterministic and avoids the live recv path. */
    net_set_dhcp_timeout_ms(0);
    int en1 = net_enable_dhcp_if(t.idx);
    int en2 = net_enable_dhcp_if(t.idx);
    int fired = net_dhcp_check_timeout();

    struct net_info info;
    int info_rc = net_get_info_if(t.idx, &info);
    net_set_dhcp_timeout_ms(saved_timeout);
    dhcp_test_end(&t);

    TEST_ASSERT_EQUAL_INT(0, en1);
    TEST_ASSERT_EQUAL_INT(0, en2);
    TEST_ASSERT_EQUAL_INT(1, fired);
    TEST_ASSERT_EQUAL_INT(0, info_rc);
    TEST_ASSERT_EQUAL_INT(NET_DHCP_FAILED, info.dhcp_status);
    TEST_ASSERT_FALSE(info.dhcp_enabled);
    TEST_ASSERT_EQUAL_HEX32(t.ip, info.ip_addr);
}

/*
 * Test: boot-time deferred DHCP does not consume its fallback budget
 * before the client actually starts.
 */
static void test_net_boot_deferred_dhcp_waits_for_real_start(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    struct dhcp_test_iface t;
    TEST_ASSERT_TRUE(dhcp_test_begin(&t));
    uint32_t saved_timeout = net_get_dhcp_timeout_ms();

    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(t.idx, t.ip, t.nm, t.gw));

    link_test_install(false);
    net_poll();

    net_set_dhcp_timeout_ms(0);
    net_test_force_boot_deferred_dhcp_if(t.idx);
    int fired = net_dhcp_check_timeout();

    struct net_info info;
    int info_rc = net_get_info_if(t.idx, &info);

    link_test_restore();
    net_poll();
    net_set_dhcp_timeout_ms(saved_timeout);
    dhcp_test_end(&t);

    TEST_ASSERT_EQUAL_INT(0, fired);
    TEST_ASSERT_EQUAL_INT(0, info_rc);
    TEST_ASSERT_EQUAL_INT(NET_DHCP_PENDING, info.dhcp_status);
    TEST_ASSERT_TRUE(info.dhcp_enabled);
    TEST_ASSERT_EQUAL_HEX32(t.ip, info.ip_addr);
}

/*
 * Test: if dhcp_start() fails, networking does not remain stuck in a
 * fake DHCP(pending) state.
 */
static void test_net_dhcp_start_failure_clears_pending_state(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    struct dhcp_test_iface t;
    TEST_ASSERT_TRUE(dhcp_test_begin(&t));
    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(t.idx, t.ip, t.nm, t.gw));

    /* The hook arms the primary interface, which is t.idx here: no link
     * changes in this test. */
    net_test_force_dhcp_start_fail();
    int en_rc = net_enable_dhcp_if(t.idx);

    struct net_info info;
    int info_rc = net_get_info_if(t.idx, &info);
    dhcp_test_end(&t);

    TEST_ASSERT_EQUAL_INT(NET_E_NO_MEM, en_rc);
    TEST_ASSERT_EQUAL_INT(0, info_rc);
    TEST_ASSERT_EQUAL_INT(NET_DHCP_DISABLED, info.dhcp_status);
    TEST_ASSERT_FALSE(info.dhcp_enabled);
    TEST_ASSERT_EQUAL_HEX32(t.ip, info.ip_addr);
}

/*
 * Test: a transient link drop during DHCP discovery pauses the timeout
 * while carrier is down, then restarts with a fresh budget on
 * reconnect.
 */
static void test_net_dhcp_link_drop_restarts_timeout(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    extern void sleep_ms(uint32_t ms);
    struct dhcp_test_iface t;
    TEST_ASSERT_TRUE(dhcp_test_begin(&t));
    uint32_t saved_timeout = net_get_dhcp_timeout_ms();

    TEST_ASSERT_EQUAL_INT(0, net_set_static_ip_if(t.idx, t.ip, t.nm, t.gw));

    link_test_install(true);
    net_poll();

    net_set_dhcp_timeout_ms(20);
    int en_rc = net_enable_dhcp_if(t.idx);

    link_test_set(false);
    net_poll();
    sleep_ms(30);
    int fired_down = net_dhcp_check_timeout();

    link_test_set(true);
    net_poll();
    int fired_up = net_dhcp_check_timeout();

    struct net_info info;
    int info_rc = net_get_info_if(t.idx, &info);

    link_test_restore();
    net_poll();
    net_set_dhcp_timeout_ms(saved_timeout);
    dhcp_test_end(&t);

    TEST_ASSERT_EQUAL_INT(0, en_rc);
    TEST_ASSERT_EQUAL_INT(0, fired_down);
    TEST_ASSERT_EQUAL_INT(0, fired_up);
    TEST_ASSERT_EQUAL_INT(0, info_rc);
    TEST_ASSERT_TRUE(info.dhcp_enabled);
    TEST_ASSERT_NOT_EQUAL(NET_DHCP_FAILED, info.dhcp_status);
}

/*
 * Test: a raw frame transmits through the registered driver's send path.
 *
 * Bypasses lwIP and ARP entirely — pushes a single Ethernet broadcast
 * frame directly into the driver's send() ops. The ARM64 MMIO driver
 * and x86-64 PCI driver both implement send() synchronously: push the
 * descriptor onto the TX virtqueue, kick, wait for used-ring completion.
 * A return value of 0 proves the full TX path works: net_driver.send →
 * virtqueue add_buf → device kick → used-ring completion.
 *
 * Uses a minimum-size (64-byte) Ethernet frame with broadcast dest,
 * the driver's MAC as source, EtherType 0x9000 (Loopback test,
 * RFC1042 §19) for the
 * payload — chosen because it doesn't depend on IP/ARP setup. The
 * actual byte content doesn't matter to the device; the test only verifies
 * that the descriptor cycle completes.
 */
/*
 * Build a minimum-size broadcast Ethernet frame in `frame` using the
 * registered driver's MAC as the source. Shared between the raw-TX
 * tests below (send path exercises that don't go through lwIP).
 */
static void test_net_build_loopback_frame(uint8_t frame[64])
{
    const struct net_driver *drv = net_get_driver();
    memset(frame, 0, 64);
    for (int i = 0; i < 6; i++) frame[i] = 0xFF;  /* broadcast dest */
    drv->get_mac(&frame[6]);                       /* source MAC */
    frame[12] = 0x90;                              /* EtherType 0x9000 */
    frame[13] = 0x00;
}

static void test_net_driver_tx(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    const struct net_driver *drv = net_get_driver();
    TEST_ASSERT_NOT_NULL(drv);

    uint8_t frame[64];
    test_net_build_loopback_frame(frame);

    int ret = drv->send(frame, sizeof(frame));
    TEST_ASSERT_MESSAGE(ret == 0, "driver send() should succeed");
}

/*
 * Test: send() now exposes a tx_reap op (#204).
 *
 * Both VirtIO drivers complete TX asynchronously: send() submits and
 * returns immediately, completion arrives later when net_poll() runs
 * the driver's tx_reap. Verify the op is actually wired up.
 */
static void test_net_driver_has_tx_reap(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    const struct net_driver *drv = net_get_driver();
    TEST_ASSERT_NOT_NULL(drv);

    /* tx_reap is OPTIONAL per net_driver.h — "drivers that complete
     * TX synchronously inside send() may leave it NULL". Only VirtIO
     * is required to expose it (#204 was specifically about
     * decoupling VirtIO TX ack from send-path spinning). Pi 5's
     * MACB driver and CDC-ECM USB net driver are synchronous and
     * deliberately leave tx_reap NULL. */
    if (drv->name && strcmp(drv->name, "virtio-net-mmio") == 0) {
        TEST_ASSERT_MESSAGE(drv->tx_reap != NULL,
            "VirtIO drivers must expose tx_reap for async completion (#204)");
    } else {
        /* Nothing to assert — tx_reap is optional for this driver. */
        TEST_PASS();
    }
}

/* Wait until the device has completed every frame sent so far, so that a
 * test starts with an empty TX pool. QEMU completes frames when the host
 * runs its device thread, which no number of polls guarantees (#1163).
 * The board drivers have no such getter: there it only polls. */
#if defined(PLATFORM_QEMU_VIRT) || defined(PLATFORM_X86_64)
static bool net_tx_drained(void *ctx)
{
    (void)ctx;
    net_poll();     /* reaps */
#if defined(PLATFORM_X86_64)
    return virtio_net_pci_tx_idle();
#else
    return virtio_net_tx_idle();
#endif
}

static bool net_wait_tx_drained(void)
{
    return test_wait_until("TX pool drained", net_tx_drained, NULL,
                           TEST_WAIT_S(30)) >= 0;
}
#else
static bool net_wait_tx_drained(void)
{
    for (int i = 0; i < 32; i++) {
        net_poll();
    }
    return true;
}
#endif

/* `n` sends in a row from an empty pool: what they returned, and the time they
 * took. The host can keep the virtual CPU off in the middle of them, for longer
 * than any limit here (#1137). So they are timed again until one round is under
 * `limit_ms`: a send that waits for the device is slow every time. A round that
 * should have been accepted whole and was not is the last, for the caller to
 * judge. */
#if defined(PLATFORM_QEMU_VIRT) || defined(PLATFORM_X86_64)
#define NET_SEND_ROUNDS     5
#else
#define NET_SEND_ROUNDS     1
#endif
struct net_sends {
    int ok, busy, other;
    uint32_t ms;        /* the fastest round */
};

static void net_timed_sends(int n, uint32_t limit_ms, struct net_sends *s)
{
    const struct net_driver *drv = net_get_driver();
    *s = (struct net_sends){ .ms = UINT32_MAX };
    uint8_t frame[64];
    test_net_build_loopback_frame(frame);
    for (int round = 0; round < NET_SEND_ROUNDS && s->ms >= limit_ms; round++) {
        TEST_ASSERT_MESSAGE(net_wait_tx_drained(),
                            "the device did not complete the frames already sent");
        s->ok = s->busy = s->other = 0;
        uint32_t start = sys_now();
        for (int i = 0; i < n; i++) {
            int ret = drv->send(frame, sizeof(frame));
            s->ok += ret == 0 ? 1 : 0;
            s->busy += ret == NET_E_BUSY ? 1 : 0;
            s->other += ret != 0 && ret != NET_E_BUSY ? 1 : 0;
        }
        uint32_t ms = sys_now() - start;
        s->ms = ms < s->ms ? ms : s->ms;
        if (s->other != 0 || (s->busy != 0 && (uint32_t)n <= drv->tx_depth)) {
            break;
        }
    }
}

/*
 * Test: send() returns promptly without spinning for completion (#204).
 *
 * The pre-#204 send() spun up to VIRTIO_NET_TX_TIMEOUT_MS (100 ms)
 * waiting for the device to ack. The async send returns as soon as
 * the descriptor is queued, which on QEMU is microseconds. 50 ms
 * catches the 100 ms spin-wait regression.
 */
static void test_net_send_returns_quickly(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    struct net_sends s;
    net_timed_sends(1, 50, &s);
    TEST_ASSERT_MESSAGE(s.ok == 1, "driver send should accept the frame");
    TEST_ASSERT_MESSAGE(s.ms < 50,
        "driver send should return promptly (async, not spin-wait) — #204");
}

/*
 * Test: send() rejects packets larger than MTU with NET_E_TOO_LARGE (#204).
 *
 * Drivers differ on their exact cap:
 *   virtio-net-mmio: 1514 B (strict Ethernet MTU)
 *   cdns-macb (Pi 5): 2048 B (TX buffer size)
 * so the test uses 8192 B — comfortably above every driver's
 * accept limit. Content irrelevant; the size check happens before
 * any pool logic runs.
 */
static void test_net_send_oversized_rejected(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    const struct net_driver *drv = net_get_driver();

    static uint8_t oversized[8192];
    int ret = drv->send(oversized, sizeof(oversized));
    TEST_ASSERT_MESSAGE(ret == NET_E_TOO_LARGE,
        "oversized send must return NET_E_TOO_LARGE (#204)");
}

/*
 * Test: pool exhaustion returns NET_E_BUSY without blocking (#204).
 *
 * The TX buffer pool is sized at 16 slots in both drivers. To
 * exhaust it without hitting the opportunistic reap in send(), we
 * need to submit more than 16 frames before any can complete. The
 * existing 8-burst test above shows 8 submits all succeed; this
 * test pushes past the pool limit and confirms the overflow path
 * returns NET_E_BUSY instead of spinning or deadlocking.
 *
 * On QEMU the device completes TX so fast that the opportunistic
 * reap inside send() keeps reclaiming slots even in a tight loop —
 * we may never actually see NET_E_BUSY. The test is written to
 * pass in either case:
 *   - if the device keeps up: all 32 submits return 0 (observed
 *     behaviour on QEMU with SLIRP)
 *   - if the pool fills: at least one returns NET_E_BUSY and none
 *     return other error codes
 * In both cases the test succeeds. The point is to prove the
 * NET_E_BUSY return is the only overflow outcome — no spin, no
 * crash, no NET_E_GENERIC.
 */
static void test_net_send_pool_exhaustion(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    /* Push past pool size (16) without any intervening net_poll */
    struct net_sends s;
    net_timed_sends(32, 500, &s);
    TEST_ASSERT_MESSAGE(s.other == 0,
        "pool overflow must only produce NET_E_BUSY, no other error codes");
    TEST_ASSERT_MESSAGE(s.ok + s.busy == 32,
        "every send must return either 0 or NET_E_BUSY (#204)");
    /* The point is catching a reintroduced spin (100 ms × 32 = 3.2 s), not
     * tight timing. */
    TEST_ASSERT_MESSAGE(s.ms < 500,
        "32 async submits must not spin — total < 500 ms");

    /* Drain completions so subsequent tests have a clean pool */
    for (int i = 0; i < 64; i++) {
        net_poll();
    }
}

/*
 * Test: multiple back-to-back sends fit in the TX buffer pool without
 * blocking, completion drains via net_poll() (#204).
 *
 * Submits min(8, the driver's tx_depth) frames in rapid succession
 * (virtio-net 16, CDC-ECM 4, #1388). With the old synchronous TX each send would
 * spin for completion; with async, all 8 submit immediately and the
 * pool absorbs them. After a few net_poll() cycles, tx_reap drains
 * the used ring and frees the slots. Asserts:
 *   - all 8 sends return 0 (no NET_E_BUSY despite back-to-back submit)
 *   - elapsed wall time well under what 8× synchronous waits would
 *     have taken (8 × 100 ms = 800 ms; we expect < 100 ms)
 *
 * Note: the test calls drv->send() directly rather than going
 * through lwIP, so net_statistics.tx_packets (maintained by
 * slm_netif_output) doesn't advance here. The pool behavior is what
 * we're validating, not lwIP accounting.
 */
static void test_net_burst_8_sends_async(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    const struct net_driver *drv = net_get_driver();
    /* Up to 8, but never more than the driver says its pool holds
     * (#1388: CDC-ECM on usb0 has 4 TX slots; virtio-net 16). Drain
     * first so frames from earlier tests do not hold slots. */
    TEST_ASSERT_MESSAGE(drv->tx_depth > 0, "driver must state its TX depth");
    int burst = drv->tx_depth < 8 ? (int)drv->tx_depth : 8;
    struct net_sends s;
    net_timed_sends(burst, 100, &s);

    static char msg[96];
    uart_snprintf(msg, sizeof(msg), "%s: %d of %d back-to-back sends fit in its %u-deep TX pool",
                  drv->name, s.ok, burst, (unsigned)drv->tx_depth);
    TEST_ASSERT_MESSAGE(s.ok == burst, msg);
    TEST_ASSERT_MESSAGE(s.ms < 100,
        "async submits should complete in <100ms (was 100ms each when sync)");

    /* Drive completion: net_poll calls tx_reap, freeing pool slots */
    for (int i = 0; i < 32; i++) {
        net_poll();
    }
}

#if defined(PLATFORM_QEMU_VIRT)
/*
 * Test: VirtIO-Net handler is registered in the GIC dispatch table (#204).
 *
 * Proves virtio_net_init wired gic_register_handler successfully.  The
 * dispatch path in kernel/arch/arm64/exceptions.c uses gic_lookup_handler
 * to route unknown SPIs to driver-provided handlers — if registration
 * silently fails (table full, or init skips it), TX completions stay
 * polled-only on hardware, defeating the point of the #204 follow-up.
 * A fast, deterministic check that doesn't depend on actual IRQ delivery
 * (which on QEMU only happens when the idle task runs daifclr+wfi).
 */
static void test_net_irq_handler_registered(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    /* Use the runtime IRQ number — the device slot is probed at init,
     * so the compile-time VIRTIO_NET_IRQ (which assumes slot 0) does
     * not match when QEMU places the device at a different slot. */
    uint32_t irq = virtio_net_get_irq();
    TEST_ASSERT_MESSAGE(irq != 0,
        "virtio_net_get_irq() returned 0 — init skipped handler registration");

    gic_handler_fn h = gic_lookup_handler(irq);
    TEST_ASSERT_NOT_NULL_MESSAGE(h,
        "gic_lookup_handler returned NULL for the registered IRQ");
    TEST_ASSERT_MESSAGE(h == virtio_net_irq_handler,
        "registered handler does not match virtio_net_irq_handler");
}

/*
 * Test: invoking virtio_net_irq_handler drains any pending TX completions
 * and bumps the IRQ-count observability counter (#204).
 *
 * Submits a few frames to push descriptors through the TX virtqueue,
 * then calls the handler directly (not via GIC — see comment above).
 * The handler reads the ISR, acks it, and drains the used ring on
 * USED_BUFFER. irq_count incrementing confirms the handler itself is
 * reachable from the dispatch path and does not early-exit on a freshly
 * initialized driver.
 *
 * Since #1051 the virtio-net SPI is really delivered to CPU 0, so the
 * device's own IRQs also run this handler (and bump irq_count) while
 * the test sends. The direct call runs with IRQs masked so no real IRQ
 * lands between the two reads, keeping the +1 check exact.
 */
static void test_net_irq_handler_drains_tx(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    const struct net_driver *drv = net_get_driver();
    uint8_t frame[64];
    test_net_build_loopback_frame(frame);

    /* Submit a few frames so the device has something to complete. */
    for (int i = 0; i < 4; i++) {
        (void)drv->send(frame, sizeof(frame));
    }

    /* Invoke the handler directly, as the IRQ vector would (IRQs
     * masked). This tests the handler body, not the dispatch path. */
    irq_flags_t flags = irq_save();
    uint32_t before = virtio_net_get_irq_count();
    virtio_net_irq_handler();
    uint32_t after = virtio_net_get_irq_count();
    irq_restore(flags);

    /* Exactly one increment: the handler ran once and did not
     * early-exit (prints the values on failure). */
    TEST_ASSERT_EQUAL_UINT32(before + 1, after);
}
#endif /* PLATFORM_QEMU_VIRT */

#if defined(PLATFORM_X86_64)
/*
 * Test: virtio-net works with its registers in a BAR above the identity map
 * (#1564). Runs after test_net_init_live and test_net_dhcp_binds, which do
 * the work; this one makes sure the BAR really was up there, and that its
 * page is mapped uncached. The plain 1 GB guest has the BAR below 4 GB, so
 * there it is ignored; `make test-x86-memmap` boots a guest where it is not.
 */
static void test_net_pci_high_bar_mapped(void)
{
    extern uint64_t pml4[];
    const struct pci_device *d = pci_find_device(0x1AF4, 0x1000);
    if (d == NULL) {
        d = pci_find_device(0x1AF4, 0x1041);
    }
    if (d == NULL || (d->bar[4] & 0x7) != 0x4 || d->bar[5] == 0) {
        TEST_IGNORE_MESSAGE("no virtio-net BAR4 above 4 GB in this guest");
        return;
    }

    uint64_t addr = ((uint64_t)d->bar[5] << 32) | (d->bar[4] & ~0xFU);
    uart_printf("[x86-highbar] virtio-net BAR4 at 0x%lx\n", (unsigned long)addr);
    /* vmm_init maps 20 GB at most. */
    TEST_ASSERT_TRUE(addr >= (20ULL << 30));
    TEST_ASSERT_TRUE(net_is_up());

    const uint64_t frame = 0x000FFFFFFFFFF000ULL;
    uint64_t e = pml4[(addr >> 39) & 511];
    TEST_ASSERT_TRUE(e & 1);
    e = ((const uint64_t *)(uintptr_t)(e & frame))[(addr >> 30) & 511];
    TEST_ASSERT_TRUE(e & 1);
    e = ((const uint64_t *)(uintptr_t)(e & frame))[(addr >> 21) & 511];
    /* Present, writable, PWT + PCD (uncached), 2 MB page, not executable;
     * accessed and dirty are the CPU's. */
    TEST_ASSERT_EQUAL_HEX64((addr & ~0x1FFFFFULL) | 0x9B | (1ULL << 63), e & ~0x60ULL);
}

/*
 * Test: MSI-X was enabled during virtio_net_pci_init (#204 item 3).
 *
 * QEMU's virtio-net-pci exposes the MSI-X capability by default.
 * If this fails, either the capability walk missed it, the programming
 * write sequence was rejected, or someone disabled MSI-X with
 * `-device virtio-net-pci,msix=off` — the last of which would make
 * TX completion fall back to polling, defeating the #204 point.
 */
static void test_net_msix_enabled(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    TEST_ASSERT_MESSAGE(virtio_net_pci_msix_enabled(),
        "MSI-X not enabled — TX completion silently fell back to polling");
}

/*
 * Test: the allocated MSI-X vector is in the x86-64 free-vector range
 * (50-63). Below 50 collides with timer/RESCHED/PIC; above 63 collides
 * with nothing yet but isn't in our convention. A value of 0 means
 * msix_enabled() returned false, which the prior test already
 * catches — assert a plausible positive number too to guard against
 * a silent drift of VIRTIO_NET_MSIX_VECTOR.
 */
static void test_net_msix_vector_is_in_range(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    uint32_t v = virtio_net_pci_get_msix_vector();
    TEST_ASSERT_MESSAGE(v >= 50 && v <= 63,
        "MSI-X vector outside the 50-63 range reserved for virtio drivers");
}

/*
 * Test: direct invocation of virtio_net_pci_irq_handler drains the
 * TX used ring and bumps the IRQ count (#204 item 3).
 *
 * Parallel of the ARM64 test_net_irq_handler_drains_tx — exercises
 * the handler body without depending on end-to-end MSI-X delivery
 * (which on QEMU in task context works but adds scheduling
 * nondeterminism to the assertion). Submits a few frames, calls
 * the handler directly, verifies the counter advanced exactly once.
 */
static void test_net_msix_handler_drains_tx(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    if (!virtio_net_pci_msix_enabled()) {
        TEST_IGNORE_MESSAGE("MSI-X not enabled — handler path not active");
        return;
    }

    const struct net_driver *drv = net_get_driver();
    uint8_t frame[64];
    test_net_build_loopback_frame(frame);

    uint32_t before = virtio_net_pci_get_irq_count();
    for (int i = 0; i < 4; i++) {
        (void)drv->send(frame, sizeof(frame));
    }
    virtio_net_pci_irq_handler(0);

    /* >= rather than == because x86-64 runs tasks with IF=1, so a
     * real MSI-X delivery can slip in between the sends and the
     * direct handler call and bump the counter ahead of ours. The
     * ARM64 equivalent uses exact-match because DAIF.I=1 blocks
     * in-task IRQ delivery. Either way the handler was reached
     * at least once, which is what this test verifies. */
    uint32_t after = virtio_net_pci_get_irq_count();
    TEST_ASSERT_MESSAGE(after >= before + 1,
        "virtio_net_pci_irq_handler did not bump irq_count — handler "
        "early-exited or counter wiring broken");
}

/*
 * Test: stuck-descriptor watchdog stays silent on normal traffic
 * (#204 item 4).
 *
 * Run a standard burst-and-drain cycle through the PCI driver.
 * Every reap either finds completions (progressed=true, watchdog
 * resets) or runs on an empty pool (tx_has_inflight=false, watchdog
 * path skipped). Either way the stall count must not advance. If
 * this fails, the watchdog is firing spuriously on healthy traffic
 * and will flood the log in production.
 */
static void test_net_pci_watchdog_quiet(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    const struct net_driver *drv = net_get_driver();
    uint8_t frame[64];
    test_net_build_loopback_frame(frame);

    uint32_t before = virtio_net_pci_get_tx_stall_count();
    for (int i = 0; i < 8; i++) {
        (void)drv->send(frame, sizeof(frame));
    }
    for (int i = 0; i < 32; i++) {
        net_poll();
    }
    uint32_t after = virtio_net_pci_get_tx_stall_count();

    TEST_ASSERT_MESSAGE(after == before,
        "TX stuck-descriptor watchdog fired on healthy traffic");
}

/*
 * Test: stuck-descriptor watchdog fires when a real stall is
 * simulated (#204 item 4).
 *
 * Can't easily stall QEMU's TX completion, and tight-loop sending
 * gets opportunistically reaped inside send() anyway. Instead the
 * driver exposes a test-only trigger that drives the watchdog's
 * inner branch with synthetic inputs: no-progress + in-flight=true
 * + elapsed > threshold. Same code path a real stall would take;
 * the counter must advance by exactly 1.
 */
static void test_net_pci_watchdog_fires_on_stall(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    uint32_t before = virtio_net_pci_get_tx_stall_count();
    virtio_net_pci_test_trigger_watchdog();
    uint32_t after = virtio_net_pci_get_tx_stall_count();

    TEST_ASSERT_MESSAGE(after == before + 1,
        "Watchdog trigger hook did not advance tx_stall_warn_count by 1");
}
#endif /* PLATFORM_X86_64 */

/*
 * Cross-platform watchdog quiet-path test. On ARM64 this uses the
 * MMIO driver's accessor; PLATFORM_X86_64 version lives above.
 * Both drivers must keep the watchdog silent on normal traffic.
 */
#if defined(PLATFORM_QEMU_VIRT)
static void test_net_mmio_watchdog_quiet(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    const struct net_driver *drv = net_get_driver();
    uint8_t frame[64];
    test_net_build_loopback_frame(frame);

    uint32_t before = virtio_net_get_tx_stall_count();
    for (int i = 0; i < 8; i++) {
        (void)drv->send(frame, sizeof(frame));
    }
    for (int i = 0; i < 32; i++) {
        net_poll();
    }
    uint32_t after = virtio_net_get_tx_stall_count();

    TEST_ASSERT_MESSAGE(after == before,
        "TX stuck-descriptor watchdog fired on healthy traffic (mmio)");
}

static void test_net_mmio_watchdog_fires_on_stall(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    uint32_t before = virtio_net_get_tx_stall_count();
    virtio_net_test_trigger_watchdog();
    uint32_t after = virtio_net_get_tx_stall_count();

    TEST_ASSERT_MESSAGE(after == before + 1,
        "Watchdog trigger hook did not advance tx_stall_warn_count by 1 (mmio)");
}
#endif /* PLATFORM_QEMU_VIRT */

/* ============================================================================
 * lwIP RNG (kernel/net/sys_arch.c)
 *
 * lwip_rand_seed mixes DTB-supplied /chosen/{rng-seed,kaslr-seed}
 * entropy into the LCG state at boot. These tests verify the seed is
 * observable in subsequent output. The underlying RNG is
 * non-cryptographic; we only verify state-mutation, not statistical
 * quality.
 * ============================================================================ */

/* lwip_rand_slm + lwip_rand_seed prototypes come from <net.h>. */

static void test_lwip_rand_seed_changes_output(void)
{
    uint32_t baseline_a = lwip_rand_slm();
    uint32_t baseline_b = lwip_rand_slm();

    static const uint8_t entropy[32] = {
        0xa1,0xb2,0xc3,0xd4,0xe5,0xf6,0x07,0x18,
        0x29,0x3a,0x4b,0x5c,0x6d,0x7e,0x8f,0x90,
        0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,
        0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x00,
    };
    lwip_rand_seed(entropy, sizeof(entropy));

    uint32_t after_a = lwip_rand_slm();
    uint32_t after_b = lwip_rand_slm();

    bool any_diff = (after_a != baseline_a) || (after_b != baseline_b);
    TEST_ASSERT_TRUE(any_diff);
}

static void test_lwip_rand_seed_null_or_zero_len_does_not_crash(void)
{
    /* Smoke test: NULL bytes and zero length must be safe inputs.
     *
     * Note: a stricter "is observably a no-op on rand_state" assertion
     * would need a state-readback hook in sys_arch.c, since
     * `lwip_rand_slm` advances state and folds in a fresh timer count
     * on every call — making "did the seed call write state?" hard to
     * observe from outside. The function's body has an early
     * `if (!bytes || len == 0) return;` guard; this test verifies the
     * guard is reachable and downstream RNG usage still works. */
    lwip_rand_seed(NULL, 32);
    lwip_rand_seed("data", 0);
    (void)lwip_rand_slm();
    TEST_ASSERT_TRUE(true);
}

static void test_lwip_rand_seed_different_inputs_diverge(void)
{
    static const uint8_t seed_a[16] = {1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1};
    static const uint8_t seed_b[16] = {2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2};

    /* Pre-roll to align timer mix between the two paths. */
    (void)lwip_rand_slm();
    (void)lwip_rand_slm();

    lwip_rand_seed(seed_a, sizeof(seed_a));
    uint32_t r1 = lwip_rand_slm();
    lwip_rand_seed(seed_b, sizeof(seed_b));
    uint32_t r2 = lwip_rand_slm();

    TEST_ASSERT_TRUE(r1 != r2);
}

/*
 * #581 regression: RX frames must come from PBUF_POOL, not the lwip
 * heap. Production fix lives in `kernel/net/lwip_slm.c::net_poll`,
 * where the per-frame `pbuf_alloc` switched from `PBUF_RAM` to
 * `PBUF_POOL`. Without that change, sustained RX exhausts the heap
 * (which is shared with TCP send/receive buffers, retransmit
 * segments, ARP queues, etc.) and large transfers stall under the
 * RX-stall watchdog.
 *
 * The test installs a wrapper driver whose `recv()` returns a
 * canned 64-byte ethertype-0x9000 frame N times. lwip routes each
 * frame to the netif input, finds no matching upper protocol, and
 * frees the pbuf. The structural assertion is "the pbuf pool was
 * exercised" — `lwip_stats.memp[MEMP_PBUF_POOL]->max` ticks above
 * its pre-burst value once at least one frame is processed. With a
 * regression to PBUF_RAM, RX would never touch the pool and `max`
 * would stay flat.
 */
/* Burst size deliberately well below PBUF_POOL_SIZE (64 in lwipopts.h)
 * so the test doesn't depend on lwip processing fully synchronously
 * against the live virtio-net RX traffic the net_pump task is also
 * driving. The structural claim (PBUF_POOL is used at all) only
 * needs the pool peak to advance — exact frame counts aren't the
 * load-bearing assertion. */
#define RX_BURST_TEST_FRAMES        32
#define RX_BURST_TEST_POLL_ITERS    128  /* generous; net_poll consumes 1/iter */

static const struct net_driver *rx_burst_test_base;
static int  rx_burst_test_remaining;
static uint8_t rx_burst_test_frame[64];

static int rx_burst_test_init(void)
{
    if (rx_burst_test_base && rx_burst_test_base->init) {
        return rx_burst_test_base->init();
    }
    return NET_OK;
}

static int rx_burst_test_send(const void *buf, size_t len)
{
    return rx_burst_test_base->send(buf, len);
}

static int rx_burst_test_recv(void *buf, size_t max_len)
{
    if (rx_burst_test_remaining <= 0) {
        return rx_burst_test_base->recv(buf, max_len);
    }

    size_t n = sizeof(rx_burst_test_frame);
    if (n > max_len) {
        n = max_len;
    }
    memcpy(buf, rx_burst_test_frame, n);
    rx_burst_test_remaining--;
    return (int)n;
}

static void rx_burst_test_get_mac(uint8_t mac[6])
{
    rx_burst_test_base->get_mac(mac);
}

static bool rx_burst_test_link_status(void)
{
    return rx_burst_test_base->link_status();
}

static void rx_burst_test_tx_reap(void)
{
    if (rx_burst_test_base->tx_reap) {
        rx_burst_test_base->tx_reap();
    }
}

/* Not const: each test sets .iface to the wrapped driver's class so the
 * wrapper takes over that driver's slot and the restore puts it back. */
static struct net_driver rx_burst_test_driver = {
    .name        = "rx-burst-test",
    .init        = rx_burst_test_init,
    .send        = rx_burst_test_send,
    .recv        = rx_burst_test_recv,
    .get_mac     = rx_burst_test_get_mac,
    .link_status = rx_burst_test_link_status,
    .tx_reap     = rx_burst_test_tx_reap,
};

static void test_net_rx_burst_uses_pbuf_pool_not_heap(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    /* Capture pre-burst state. The pbuf pool peak is what
     * differentiates PBUF_POOL (touched at least once) from PBUF_RAM
     * (pool never touched). */
    struct net_watchdog_snapshot before;
    net_watchdog_get(&before);

    /* Build a 64-byte broadcast-dest ethertype-0x9000 frame. lwip
     * accepts the netif input but finds no matching upper protocol
     * and frees the pbuf — no TCP/UDP state retained. */
    test_net_build_loopback_frame(rx_burst_test_frame);

    /* Install the wrapper driver; subsequent net_poll() calls pull
     * RX_BURST_TEST_FRAMES copies of the canned frame. */
    rx_burst_test_base = net_get_driver();
    TEST_ASSERT_NOT_NULL(rx_burst_test_base);
    rx_burst_test_driver.iface = rx_burst_test_base->iface;
    rx_burst_test_remaining = RX_BURST_TEST_FRAMES;
    net_register_driver(&rx_burst_test_driver);

    for (int i = 0; i < RX_BURST_TEST_POLL_ITERS &&
                    rx_burst_test_remaining > 0; i++) {
        net_poll();
    }

    /* Restore the original driver before asserting so a failure
     * doesn't leave the test wrapper installed for downstream tests.
     *
     * Order matters: clear `rx_burst_test_remaining` first so any
     * in-flight wrapper-recv call from net_pump_task running on a
     * different CPU falls into the delegate-to-base path; then swap
     * `active_driver` back to the real driver. We deliberately do
     * NOT null `rx_burst_test_base` afterwards — leaving it pointing
     * at the (still-valid) real driver keeps a late wrapper call
     * safe to dereference. The pump task may sit on the wrapper for
     * one more poll iteration after the swap; that's harmless. */
    rx_burst_test_remaining = 0;
    net_register_driver(rx_burst_test_base);

    struct net_watchdog_snapshot after;
    net_watchdog_get(&after);

    /* All N frames must have been delivered to the netif input
     * without dropping. Note `rx_packets` is monotonic and may
     * include packets the live driver received during the test
     * window — assert >= delta, not equality. */
    TEST_ASSERT_TRUE(after.rx_packets >= before.rx_packets +
                     RX_BURST_TEST_FRAMES);
    TEST_ASSERT_EQUAL_UINT64(before.rx_dropped, after.rx_dropped);

    /* Load-bearing claim: PBUF_POOL was actually used during the
     * burst. With the production fix in place, every RX frame allocs
     * a pool slot, lwip processes it (ethertype 0x9000 has no upper-
     * layer handler so it's freed at the eth-input default case),
     * and the pbuf returns to the pool. Pool peak rises to at least
     * 1 (transient during processing). Without the fix (PBUF_RAM
     * regression), the pool is never touched and peak stays at 0.
     *
     * Earlier revisions of this test asserted `peak_after >
     * peak_before` (strict delta). That worked accidentally because
     * pre-fix unknown ethertypes leaked pbufs in the pool — the peak
     * grew monotonically with each frame. With the leak fixed (#581),
     * pool churns through alloc-free pairs so the peak settles at 1
     * for the whole burst. The correct invariant is "peak >= 1 at
     * any point during the burst", which the post-burst max captures
     * since lwip_stats.memp[].max is monotonic. */
#if MEMP_STATS
    uint32_t pbuf_pool_max_after =
        (uint32_t)lwip_stats.memp[MEMP_PBUF_POOL]->max;
    TEST_ASSERT_TRUE(pbuf_pool_max_after >= 1);
#endif

    /* Sanity: heap usage stayed bounded. Even with PBUF_RAM the
     * heap settles back to baseline after the burst (lwip drops
     * unrouted ethertype-0x9000 frames promptly), so this is a
     * coarser check — the pool-peak assertion above is the load-
     * bearing one. */
#if MEM_STATS
    TEST_ASSERT_TRUE(after.heap_used_peak < (MEM_SIZE - 1024u));
#endif
}

/*
 * #25 direct RX path (lwip_slm.c net_poll): the driver's recv() writes
 * into a pool pbuf allocated before net_poll knows whether a frame is
 * waiting. Three properties, each guarding one line:
 *  (a) an empty poll frees that pbuf: RXD_EMPTY_POLLS polls with nothing
 *      buffered fail no pool allocation and leave the pool's in-use count
 *      where it was. Without the pbuf_free on len <= 0 every poll leaks
 *      one pbuf; earlier tests poll too, so by the time this test runs
 *      the pool is usually exhausted and the failures are what show;
 *  (b) a 60-byte frame reaches lwIP as 60 bytes, not as the 1536-byte
 *      buffer (pbuf_realloc; slot_input_pbuf counts p->tot_len), and
 *      through the direct path (the copy-path counter does not move);
 *  (c) with net_rx_set_direct(false) the same burst goes through the copy
 *      path (counter advances by the burst) and is delivered; the setting
 *      is restored after.
 * The wrapper takes over the primary driver's own slot (.iface) and never
 * delegates to it, so every frame on that slot during the test is ours;
 * counters are read for that slot only (net_get_stats_if), so traffic on
 * another interface (usb0 beside eth0) does not count. Test kernels do
 * not spawn net_pump (main.c, !ENABLE_BOOT_TESTS), so only this test
 * polls during it.
 */
#define RXD_EMPTY_POLLS   200
#define RXD_FRAMES        8
#define RXD_FRAME_LEN     60

extern uint64_t net_test_rx_copy_frames(int idx);

static int rxd_remaining;
static size_t rxd_len;

static int rxd_recv(void *buf, size_t max_len)
{
    if (__atomic_load_n(&rxd_remaining, __ATOMIC_ACQUIRE) <= 0) {
        return 0;
    }
    size_t n = rxd_len < max_len ? rxd_len : max_len;
    memcpy(buf, rx_burst_test_frame, n);
    __atomic_sub_fetch(&rxd_remaining, 1, __ATOMIC_ACQ_REL);
    return (int)n;
}

static struct net_driver rxd_driver = {
    .name        = "rx-direct-test",
    .init        = rx_burst_test_init,
    .send        = rx_burst_test_send,
    .recv        = rxd_recv,
    .get_mac     = rx_burst_test_get_mac,
    .link_status = rx_burst_test_link_status,
    .tx_reap     = rx_burst_test_tx_reap,
};

struct rxd_result {
    uint64_t bytes;         /* rx_bytes delta on the slot */
    uint64_t copy_frames;   /* copy-path frames on the slot */
};

/* Deliver RXD_FRAMES frames of RXD_FRAME_LEN through net_poll. */
static struct rxd_result rxd_burst(int idx)
{
    struct net_stats a, b;
    uint64_t c0 = net_test_rx_copy_frames(idx);
    net_get_stats_if(idx, &a);
    rxd_len = RXD_FRAME_LEN;
    __atomic_store_n(&rxd_remaining, RXD_FRAMES, __ATOMIC_RELEASE);
    for (int i = 0; i < 64 && __atomic_load_n(&rxd_remaining, __ATOMIC_ACQUIRE) > 0; i++) {
        net_poll();
    }
    net_poll();   /* let a concurrent net_pump pass finish its frame */
    net_get_stats_if(idx, &b);
    struct rxd_result r = {
        .bytes = b.rx_bytes - a.rx_bytes,
        .copy_frames = net_test_rx_copy_frames(idx) - c0,
    };
    return r;
}

static void test_net_rx_direct_path(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    test_net_build_loopback_frame(rx_burst_test_frame);
    rx_burst_test_base = net_get_driver();
    TEST_ASSERT_NOT_NULL(rx_burst_test_base);
    int idx = (int)rx_burst_test_base->iface;
    bool was_direct = net_rx_get_direct();
    net_rx_set_direct(true);

    __atomic_store_n(&rxd_remaining, 0, __ATOMIC_RELEASE);
    rxd_driver.iface = rx_burst_test_base->iface;
    net_register_driver(&rxd_driver);

    /* (a) empty polls leave the pool as they found it. */
    struct net_watchdog_snapshot w0, w1;
    net_poll();
    net_watchdog_get(&w0);
    for (int i = 0; i < RXD_EMPTY_POLLS; i++) {
        net_poll();
    }
    net_watchdog_get(&w1);

    /* (b) frame length and path on the direct path. */
    struct rxd_result direct = rxd_burst(idx);

    /* (c) the copy path still works. */
    net_rx_set_direct(false);
    struct rxd_result copy = rxd_burst(idx);
    net_rx_set_direct(was_direct);

    __atomic_store_n(&rxd_remaining, 0, __ATOMIC_RELEASE);
    net_register_driver(rx_burst_test_base);

    TEST_ASSERT_TRUE_MESSAGE(w1.pbuf_pool_err == w0.pbuf_pool_err,
                             "pool allocations failed during empty polls");
    TEST_ASSERT_TRUE_MESSAGE(w1.pbuf_pool_used <= w0.pbuf_pool_used + 4,
                             "empty polls leaked pool pbufs");
    TEST_ASSERT_EQUAL_UINT64((uint64_t)RXD_FRAMES * RXD_FRAME_LEN, direct.bytes);
    TEST_ASSERT_EQUAL_UINT64(0, direct.copy_frames);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)RXD_FRAMES * RXD_FRAME_LEN, copy.bytes);
    TEST_ASSERT_EQUAL_UINT64(RXD_FRAMES, copy.copy_frames);
    TEST_ASSERT_EQUAL(was_direct, net_rx_get_direct());
}

/*
 * #581 throughput follow-up: net_poll must drain ALL frames the
 * driver has buffered, not just one. Pre-fix net_poll() called
 * active_driver->recv() exactly once and bailed; with TCP fragmenting
 * an 8 KB framed `xput chunk` command into ~6 segments and net_pump
 * running at ~100 Hz, that single-frame-per-tick cadence put a 60 ms
 * floor on per-chunk turnaround and capped 1 GB upload throughput at
 * ~2 MB/min. Post-fix, net_poll loops until recv returns 0.
 *
 * This test asserts the loop semantics directly: queue MULTIPLE
 * frames in the wrapper driver, call net_poll() exactly ONCE, and
 * verify rx_packets advanced by the queued count. Pre-fix this
 * delta would be 1; post-fix it equals the queued count.
 */
#define RX_DRAIN_TEST_FRAMES   4

static void test_net_poll_drains_all_buffered_frames(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    test_net_build_loopback_frame(rx_burst_test_frame);

    rx_burst_test_base = net_get_driver();
    TEST_ASSERT_NOT_NULL(rx_burst_test_base);

    struct net_watchdog_snapshot before;
    net_watchdog_get(&before);

    /* Queue N frames in the wrapper. Each `recv()` returns one and
     * decrements the counter; when zero, the wrapper falls through
     * to the live driver. After this assignment, rx_burst_test_recv
     * returns the canned frame N times. */
    rx_burst_test_driver.iface = rx_burst_test_base->iface;
    rx_burst_test_remaining = RX_DRAIN_TEST_FRAMES;
    net_register_driver(&rx_burst_test_driver);

    /* The load-bearing call: ONE net_poll. Pre-fix, this drains
     * exactly 1 frame (recv called once); post-fix, it loops until
     * recv returns 0 and drains all N. */
    net_poll();

    /* Restore the real driver. Order matters per the burst test:
     * clear the counter first so any in-flight wrapper-recv from a
     * concurrent net_pump tick falls into the delegate path, then
     * swap active_driver. */
    rx_burst_test_remaining = 0;
    net_register_driver(rx_burst_test_base);

    struct net_watchdog_snapshot after;
    net_watchdog_get(&after);

    /* Strict delta: rx_packets MUST have advanced by exactly
     * RX_DRAIN_TEST_FRAMES from this single net_poll call.
     * `>= +N` rather than `== +N` only because net_pump is also
     * polling concurrently and may have processed real traffic
     * (DHCP renewals, ARP) during this test window. The
     * load-bearing claim is "more than 1 frame drained per tick";
     * the +N lower bound covers that without flaking on background
     * traffic. */
    TEST_ASSERT_TRUE(after.rx_packets >= before.rx_packets +
                     RX_DRAIN_TEST_FRAMES);

    /* Counter must hit zero — proves recv was called RX_DRAIN_TEST_FRAMES
     * times within the single net_poll. If only 1 frame was drained,
     * remaining would be (N-1). */
    TEST_ASSERT_EQUAL_INT(0, rx_burst_test_remaining);

    /* No drops — pool/heap budgets are unchanged from the test_net_rx_burst
     * test which already exercises the same path with 32 frames. */
    TEST_ASSERT_EQUAL_UINT64(before.rx_dropped, after.rx_dropped);
}

/*
 * #585: regression test for the chained-pbuf RX assembly path.
 *
 * The #581 fix replaced a contiguous `memcpy(p->payload, src, len)`
 * in lwip_slm.c's RX loop with `pbuf_take(p, src, len)`. The new
 * call walks the pbuf chain so frames longer than PBUF_POOL_BUFSIZE
 * (1536 B) are populated correctly across multiple pool slots; the
 * old memcpy would silently truncate them to the first slot's
 * worth.
 *
 * The existing `test_net_rx_burst_uses_pbuf_pool_not_heap` only
 * covers 64-byte frames, so the chained-pbuf code path is not
 * exercised by it. Since #25 the default RX path is "direct" (the
 * driver writes into a single pool pbuf, test_net_rx_direct_path);
 * pbuf_take runs on the copy path only: `net rx copy`, and the direct
 * path's fallback when a pool pbuf is smaller than a frame or the pool
 * is empty. That path's static `rx_packet_buf` is no larger than a pool
 * slot, so a wrapper driver can't reach the chain threshold through
 * `recv()`. This test calls `net_test_inject_rx_frame`, which bypasses
 * the recv buffer cap but goes through the same `slot_input_frame`
 * helper as the copy path, so a regression of pbuf_take to memcpy
 * fails both that path and this test.
 *
 * Frame size: 3000 B (2× PBUF_POOL_BUFSIZE = 3072), guaranteed to
 * span at least two pool slots. Ethertype 0x9000 has no upper-layer
 * handler, so lwIP frees the pbuf at the eth-input default case
 * after parsing the header — the chain assembly is what matters,
 * not whether anyone consumed the payload.
 *
 * Pre-fix regression mode: bytes past offset 1536 are junk
 * (whatever was in the second pool slot before alloc). lwIP's
 * ethernet_input only inspects the L2 header so the corrupted
 * tail wouldn't surface as a parse error — the bug would silently
 * affect any future caller that consumes bigger frames (jumbo
 * support, tunneled protocols, etc.). This test pins the assembly
 * itself: rx_packets advances by 1, rx_dropped doesn't.
 */
#define CHAINED_PBUF_TEST_FRAME_LEN  3000

static uint8_t chained_pbuf_test_frame[CHAINED_PBUF_TEST_FRAME_LEN];

extern int net_test_inject_rx_frame(const uint8_t *frame, size_t len);
extern int net_test_alloc_take_readback(const uint8_t *frame, size_t len,
                                        uint8_t *dest, size_t dest_len);

static uint8_t chained_pbuf_readback[CHAINED_PBUF_TEST_FRAME_LEN];

static void test_net_rx_chained_pbuf_assembly(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    /* Build the frame: standard broadcast Ethernet header followed
     * by a deterministic byte pattern. The byte-pattern (vs all-
     * zeros) is the load-bearing fixture for the readback assertion
     * below — a regression of pbuf_take to a contiguous memcpy
     * would leave bytes past offset 1536 as whatever was in the
     * second pool slot before alloc, which is almost never our
     * deterministic pattern. */
    static const uint8_t bcast_mac[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    memcpy(chained_pbuf_test_frame + 0, bcast_mac, 6);     /* dst */
    memcpy(chained_pbuf_test_frame + 6, bcast_mac, 6);     /* src */
    chained_pbuf_test_frame[12] = 0x90;                    /* ethertype hi */
    chained_pbuf_test_frame[13] = 0x00;                    /* ethertype lo */
    for (size_t i = 14; i < CHAINED_PBUF_TEST_FRAME_LEN; i++) {
        chained_pbuf_test_frame[i] = (uint8_t)(i & 0xFF);
    }

    /* Phase 1: production code-path smoke check.
     *
     * Drive `net_input_frame_into_stack` end-to-end via the inject
     * hook: alloc + take + slm_netif.input. Asserts the chain alloc
     * doesn't fail and the frame doesn't get dropped at any step in
     * the production helper. Doesn't byte-compare — see phase 2 for
     * that. */
    struct net_watchdog_snapshot before;
    net_watchdog_get(&before);

    int inject_rc = net_test_inject_rx_frame(chained_pbuf_test_frame,
                                             CHAINED_PBUF_TEST_FRAME_LEN);
    TEST_ASSERT_EQUAL_INT(CHAINED_PBUF_TEST_FRAME_LEN, inject_rc);

    struct net_watchdog_snapshot after;
    net_watchdog_get(&after);

    TEST_ASSERT_TRUE(after.rx_packets >= before.rx_packets + 1);
    TEST_ASSERT_EQUAL_UINT64(before.rx_dropped, after.rx_dropped);

    /* Phase 2: chain-assembly correctness.
     *
     * Drive the same alloc + pbuf_take pair, then read the assembled
     * chain back into `chained_pbuf_readback` via pbuf_copy_partial
     * (which walks the chain). Byte-compare against the source. A
     * regression of pbuf_take to `memcpy(p->payload, src, len)`
     * would only populate the first pool slot's worth (1536 B), and
     * pbuf_copy_partial would copy the still-uninitialized contents
     * of the second slot for offsets [1536, 3000) — the byte-
     * compare fails immediately at offset 1536.
     *
     * Done as a separate test hook (not via inject above) because
     * inject hands the pbuf to slm_netif.input, which frees it
     * before we can inspect — and lwIP's ethernet_input only reads
     * the L2 header so it can't see chain corruption past offset
     * 14. The duplication of alloc + take in this hook is documented
     * in the helper's docblock. */
    memset(chained_pbuf_readback, 0xAA, sizeof(chained_pbuf_readback));
    int rb_rc = net_test_alloc_take_readback(
        chained_pbuf_test_frame,
        CHAINED_PBUF_TEST_FRAME_LEN,
        chained_pbuf_readback,
        sizeof(chained_pbuf_readback));
    TEST_ASSERT_EQUAL_INT(CHAINED_PBUF_TEST_FRAME_LEN, rb_rc);
    TEST_ASSERT_EQUAL_MEMORY(chained_pbuf_test_frame,
                             chained_pbuf_readback,
                             CHAINED_PBUF_TEST_FRAME_LEN);
}

/*
 * #609: net_shutdown / net_init cycle leaves the stack in a usable
 * state.
 *
 * The shutdown path tears down the netif, aborts every TCP PCB,
 * releases the DHCP lease, and resets the RX-stall watchdog. The
 * subsequent net_init must succeed (lwip_init is one-shot but the
 * netif setup is re-runnable) and net_is_up() must report true.
 *
 * Pre-fix, net_init had only the early-return guard `if
 * (net_initialized) return 0;` — there was no inverse to drop the
 * netif and reset state. A wedge required a full kexec.
 *
 * Test does the cycle once to catch the most likely regression
 * (e.g., an attempt to call lwip_init twice would corrupt the
 * memp pool free lists and any subsequent allocation would fail
 * or assert; netif_remove without resetting net_initialized would
 * leave the state inconsistent).
 */
static void test_net_shutdown_then_init_succeeds(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    /* Snapshot the watchdog state to verify it was reset. */
    struct net_watchdog_snapshot before_shutdown;
    net_watchdog_get(&before_shutdown);

    int rc = net_shutdown();
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_FALSE(net_is_up());

    /* Watchdog state must be cleared post-shutdown. */
    struct net_watchdog_snapshot after_shutdown;
    net_watchdog_get(&after_shutdown);
    TEST_ASSERT_FALSE(after_shutdown.armed);
    TEST_ASSERT_FALSE(after_shutdown.alarmed);
    TEST_ASSERT_EQUAL_UINT(0, after_shutdown.stall_events);
    TEST_ASSERT_EQUAL_UINT(0, after_shutdown.recovery_events);

    /* Idempotent: a second shutdown is a no-op. */
    rc = net_shutdown();
    TEST_ASSERT_EQUAL_INT(0, rc);

    /* Re-init must succeed. lwip_init() is gated behind a separate
     * `lwip_subsystem_initialized` flag so a second call here
     * does NOT re-run it (which would corrupt pool free lists);
     * only the netif setup runs. */
    rc = net_init();
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE(net_is_up());
}

/*
 * PR #630: net_shutdown must clear in-tree listeners' static
 * `listen_pcb` pointers before lwIP frees the underlying memory.
 *
 * Pre-fix, net_shutdown walked tcp_listen_pcbs and tcp_close()'d
 * each pcb directly. lwIP freed the memp slot, but tcp_shell_server
 * and tcp_telemetry_server each kept their cached static pointers
 * dangling. The first start after net cycling hit
 * `if (listen_pcb) return early`, the next stop tcp_close()'d
 * freed memory and corrupted the MEMP_TCP_PCB_LISTEN free list,
 * and the following start tripped `tcp_free: LISTEN` deep in lwIP.
 *
 * The fix invokes tcp_shell_server_stop() / tcp_telemetry_server_stop()
 * before the listen-pcb walk so each owner nullifies its own pointer.
 * This test verifies that contract: bring up the listeners, run
 * net_shutdown, observe both `_running()` queries return false. A
 * regression that re-introduces the dangling pointer would leave
 * `_running()` returning true (because the static is non-NULL),
 * which is the exact precondition that turned into a UAF.
 */
static void test_net_shutdown_clears_in_tree_listeners(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    /* Bring telnetd up. Pick port 2324 to avoid colliding with any
     * external state on the default 2323. */
    int rc = tcp_shell_server_start(2324);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_MESSAGE(tcp_shell_server_running(),
        "tcp_shell_server should be running after start");

    /* Bring telemetry up too — same UAF risk applied to it pre-fix. */
    int trc = tcp_telemetry_server_start(0);  /* 0 = default port */
    TEST_ASSERT_EQUAL_INT(0, trc);
    TEST_ASSERT_MESSAGE(tcp_telemetry_server_running(),
        "tcp_telemetry_server should be running after start");

    /* Tear the network down. The pre-fix bug was that this left
     * each listener's static pointer dangling. */
    int sd = net_shutdown();
    TEST_ASSERT_EQUAL_INT(0, sd);

    /* The fix's load-bearing assertion: net_shutdown must invoke
     * each listener's _stop() so the static pointer is cleared.
     * If either of these fails, the next telnetd/telemetry start
     * would observe a non-NULL stale pointer and short-circuit
     * (PR #630 root cause). */
    TEST_ASSERT_MESSAGE(!tcp_shell_server_running(),
        "tcp_shell_server's listen_pcb must be cleared by net_shutdown — "
        "a non-NULL value here is the dangling pointer that triggers "
        "`tcp_free: LISTEN` on the next start/stop/start cycle (PR #630)");
    TEST_ASSERT_MESSAGE(!tcp_telemetry_server_running(),
        "tcp_telemetry_server's listen_pcb must be cleared by "
        "net_shutdown for the same reason (PR #630)");

    /* Re-init the network so subsequent tests have a clean state.
     * Mirrors test_net_shutdown_then_init_succeeds's tail. */
    rc = net_init();
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE(net_is_up());

    /* #1415: net_init restarts both, on the ports they had. */
    TEST_ASSERT_TRUE(tcp_shell_server_running());
    TEST_ASSERT_EQUAL_UINT16(2324, tcp_shell_server_port());
    TEST_ASSERT_TRUE(tcp_telemetry_server_running());
    tcp_shell_server_stop();
    tcp_telemetry_server_stop();
}

/*
 * #1415: listeners across net restart, probed over 127.0.0.1.
 *
 * A probe is a raw lwIP client: it counts as accepted when the
 * three-way handshake completes (the listener answered the SYN), as
 * refused on RST or error. The loopback netif is lwIP's own and stays
 * across net_shutdown; net_poll drives it only while the stack is up,
 * so probes run only then.
 */
struct lo_probe {
    volatile bool connected;   /* handshake completed (sticky) */
    volatile bool freed;       /* tcp_err ran: lwIP freed the pcb */
};

static err_t lo_probe_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)pcb;
    if (err == ERR_OK) {
        ((struct lo_probe *)arg)->connected = true;
    }
    return ERR_OK;
}

static void lo_probe_err(void *arg, err_t err)
{
    (void)err;
    /* A listener with no accept callback aborts right after the
     * handshake, so the RST can land in the same net_poll as the
     * SYN-ACK: `connected` stays set. */
    ((struct lo_probe *)arg)->freed = true;
}

static bool lo_accepts(uint16_t port)
{
    struct lo_probe pr = { 0 };
    ip_addr_t lo;
    IP_ADDR4(&lo, 127, 0, 0, 1);
    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    err_t e = ERR_MEM;
    if (pcb != NULL) {
        tcp_arg(pcb, &pr);
        tcp_err(pcb, lo_probe_err);
        e = tcp_connect(pcb, &lo, port, lo_probe_connected);
        if (e != ERR_OK) {
            tcp_arg(pcb, NULL);
            tcp_err(pcb, NULL);
            tcp_abort(pcb);
        }
    }
    lwip_core_unlock(lev);
    if (e != ERR_OK) {
        return false;
    }
    uint32_t start = sys_now();
    while (!pr.connected && !pr.freed && (sys_now() - start) < 3000u) {
        net_poll();
    }
    /* Connected or timed out: the pcb is still ours unless lwIP freed it.
     * Test `freed` under the core lock: net_pump can run lwIP (and call
     * lo_probe_err) between an unlocked check and the abort. */
    lev = lwip_core_lock();
    if (!pr.freed) {
        tcp_arg(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_abort(pcb);
    }
    lwip_core_unlock(lev);
    /* Let the server side see the RST and free its session. */
    for (int i = 0; i < 20; i++) {
        net_poll();
    }
    return pr.connected;
}

#define T1415_TELNETD_PORT  2326u   /* 2325 is telemetryd's default */
#define T1415_IPERF3D_PORT  5299u
#define T1415_SSHD_PORT     2299u
#define T1415_FOREIGN_PORT  2398u

static void t1415_stop_all(void);

static void t1415_start_all(void)
{
    t1415_stop_all();   /* a failed earlier test may have left some up */
    TEST_ASSERT_EQUAL_INT(0, tcp_shell_server_start(T1415_TELNETD_PORT));
    TEST_ASSERT_EQUAL_INT(0, tcp_telemetry_server_start(0));
    TEST_ASSERT_EQUAL_INT(NET_OK, iperf3d_start(T1415_IPERF3D_PORT));
#if defined(NET_SSHD)
    sshd_test_release_all_slots();
    TEST_ASSERT_EQUAL_INT(SSHD_OK, sshd_start(T1415_SSHD_PORT));
#endif
}

#if defined(NET_SSHD)
/* Sleeps: a session ends in its own task, which has idle priority. */
static bool t1415_ssh_ended(void *ctx)
{
    (void)ctx;
    struct sshd_stats st;
    net_poll();
    task_sleep_ms(2);
    sshd_get_stats(&st);
    return st.active == 0;
}
#endif

static void t1415_stop_all(void)
{
    tcp_shell_server_stop();
    tcp_telemetry_server_stop();
    iperf3d_stop();
#if defined(NET_SSHD)
    sshd_stop();
    /* The tests that follow take the slots (#1687). */
    (void)test_wait_until("ssh sessions ended", t1415_ssh_ended, NULL, TEST_WAIT_S(5));
#endif
    for (int i = 0; i < 20; i++) {
        net_poll();
    }
}

static void t1415_assert_all_accept(const char *when)
{
    TEST_ASSERT_TRUE_MESSAGE(lo_accepts(T1415_TELNETD_PORT), when);
    TEST_ASSERT_TRUE_MESSAGE(lo_accepts(tcp_telemetry_server_port()), when);
    TEST_ASSERT_TRUE_MESSAGE(lo_accepts(T1415_IPERF3D_PORT), when);
#if defined(NET_SSHD)
    TEST_ASSERT_TRUE_MESSAGE(lo_accepts(T1415_SSHD_PORT), when);
#endif
}

/*
 * #1415: after a net restart every listening service accepts again,
 * with no command from the operator, and the owner table covered every
 * listener (none left for the "no owner row" path). Before the fix sshd
 * still held its freed listen pcb: sshd_listening() stayed true across
 * the shutdown and nothing answered on its port.
 */
static void test_net_restart_each_service_accepts(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    t1415_start_all();
    t1415_assert_all_accept("before net restart");

    for (int cycle = 0; cycle < 3; cycle++) {
        TEST_ASSERT_EQUAL_INT(0, net_shutdown());
        TEST_ASSERT_EQUAL_UINT32(0, net_shutdown_unowned_listeners());
        TEST_ASSERT_FALSE(tcp_shell_server_running());
        TEST_ASSERT_FALSE(tcp_telemetry_server_running());
        struct iperf3d_status ist;
        iperf3d_get_status(&ist);
        TEST_ASSERT_FALSE(ist.listening);
#if defined(NET_SSHD)
        TEST_ASSERT_FALSE_MESSAGE(sshd_listening(),
            "sshd must give up its listen pcb in net_shutdown (#1415)");
#endif
        TEST_ASSERT_EQUAL_INT(0, net_init());
        TEST_ASSERT_TRUE(tcp_shell_server_running());
        TEST_ASSERT_EQUAL_UINT16(T1415_TELNETD_PORT, tcp_shell_server_port());
        TEST_ASSERT_TRUE(tcp_telemetry_server_running());
        iperf3d_get_status(&ist);
        TEST_ASSERT_TRUE(ist.listening);
        TEST_ASSERT_EQUAL_UINT16(T1415_IPERF3D_PORT, ist.port);
#if defined(NET_SSHD)
        TEST_ASSERT_TRUE(sshd_listening());
        TEST_ASSERT_EQUAL_UINT16(T1415_SSHD_PORT, sshd_listen_port());
#endif
        t1415_assert_all_accept("after net restart");
    }
    t1415_stop_all();
}

/*
 * #1415, the hardware failure: net restart, then `sshd stop` closed a
 * listen-pcb slot lwIP had reused for another listener, and iperf3d
 * reported "listening" while its port refused. After a restart, sshd
 * stop must leave every other listener accepting, and sshd start must
 * bring sshd's own port back.
 */
static void test_net_restart_then_sshd_stop_keeps_other_listeners(void)
{
#if !defined(NET_SSHD)
    TEST_IGNORE_MESSAGE("sshd is built only with NET_SSHD=ON");
#else
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    t1415_start_all();
    TEST_ASSERT_EQUAL_INT(0, net_shutdown());
    TEST_ASSERT_EQUAL_INT(0, net_init());

    TEST_ASSERT_EQUAL_INT(SSHD_OK, sshd_stop());
    TEST_ASSERT_FALSE(sshd_listening());
    TEST_ASSERT_FALSE_MESSAGE(lo_accepts(T1415_SSHD_PORT),
        "sshd's port must refuse after sshd stop");
    TEST_ASSERT_TRUE_MESSAGE(lo_accepts(T1415_TELNETD_PORT),
        "telnetd must still accept after sshd stop");
    TEST_ASSERT_TRUE_MESSAGE(lo_accepts(tcp_telemetry_server_port()),
        "telemetryd must still accept after sshd stop");
    TEST_ASSERT_TRUE_MESSAGE(lo_accepts(T1415_IPERF3D_PORT),
        "iperf3d must still accept after sshd stop");

    TEST_ASSERT_EQUAL_INT(SSHD_OK, sshd_start(T1415_SSHD_PORT));
    t1415_assert_all_accept("after sshd stop + start");
    t1415_stop_all();
#endif
}

/*
 * #1415: net_shutdown never frees a listen pcb it has no owner row
 * for. The test owns one here; it must stay allocated, be counted, and
 * accept again after net_init (it would be a freed slot before the
 * fix, with this test's pointer dangling).
 */
static void test_net_shutdown_leaves_unowned_listener_open(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    struct tcp_pcb *l = NULL;
    if (pcb != NULL) {
        ip_addr_t any = IPADDR4_INIT(IPADDR_ANY);
        if (tcp_bind(pcb, &any, T1415_FOREIGN_PORT) == ERR_OK) {
            l = tcp_listen(pcb);
        }
        if (l == NULL) {
            tcp_close(pcb);
        }
    }
    lwip_core_unlock(lev);
    TEST_ASSERT_NOT_NULL(l);

    TEST_ASSERT_EQUAL_INT(0, net_shutdown());
    uint32_t unowned = net_shutdown_unowned_listeners();
    bool still_listed = false;
    lev = lwip_core_lock();
    for (struct tcp_pcb_listen *p = tcp_listen_pcbs.listen_pcbs; p != NULL; p = p->next) {
        still_listed = still_listed || ((struct tcp_pcb *)p == l);
    }
    lwip_core_unlock(lev);
    TEST_ASSERT_EQUAL_INT(0, net_init());
    bool accepts = lo_accepts(T1415_FOREIGN_PORT);   /* no accept cb: lwIP aborts after the handshake */

    lev = lwip_core_lock();
    tcp_close(l);
    lwip_core_unlock(lev);

    TEST_ASSERT_EQUAL_UINT32(1, unowned);
    TEST_ASSERT_TRUE_MESSAGE(still_listed,
        "net_shutdown must not free a listen pcb it does not own (#1415)");
    TEST_ASSERT_TRUE(accepts);
}

#if defined(NET_SSHD)
/*
 * #1687: sshd's receive path after a lost segment.
 *
 * A client on 127.0.0.1 sends to an sshd slot and its first segment is
 * lost, so lwIP holds the rest out of order and hands everything over
 * as one chain when the segment comes again. The chain is larger than
 * sshd's receive ring. The test takes the place of the session task and
 * reads through wolfSSH's receive callback.
 */
#define T1687_PORT        2297u
#define T1687_BURST       14000u    /* about 10 segments: over the 8191-byte ring */
#define T1687_WAIT_MS     8000u     /* covers a retransmission timeout */

static struct {
    void           *slot;
    struct tcp_pcb *listener;
    struct tcp_pcb *server;
    struct tcp_pcb *client;
    bool            connected;
    uint32_t        sent;
    uint32_t        got;
    bool            in_order;
    bool            eof;
    uint32_t        heap_before;
} t1687;

static uint8_t t1687_byte(uint32_t i)
{
    return (uint8_t)(i * 7u + (i >> 8) * 31u);
}

static err_t t1687_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || newpcb == NULL) {
        return ERR_VAL;
    }
    tcp_backlog_accepted(newpcb);
    t1687.server = newpcb;
    sshd_test_attach_pcb(t1687.slot, newpcb);
    return ERR_OK;
}

static err_t t1687_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    (void)pcb;
    t1687.connected = (err == ERR_OK);
    return ERR_OK;
}

static void t1687_client_err(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    t1687.client = NULL;
}

static bool t1687_open(void)
{
    memset(&t1687, 0, sizeof(t1687));
    t1687.in_order = true;
    t1687.heap_before = (uint32_t)lwip_stats.mem.used;
    sshd_test_release_all_slots();
    t1687.slot = sshd_test_take_slot();
    if (t1687.slot == NULL) {
        return false;
    }
    ip_addr_t lo;
    IP_ADDR4(&lo, 127, 0, 0, 1);
    sys_prot_t lev = lwip_core_lock();
    struct tcp_pcb *l = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (l != NULL && tcp_bind(l, &lo, T1687_PORT) == ERR_OK) {
        t1687.listener = tcp_listen(l);
    }
    if (t1687.listener == NULL) {
        if (l != NULL) {
            tcp_close(l);
        }
    } else {
        tcp_accept(t1687.listener, t1687_accept);
        t1687.client = tcp_new_ip_type(IPADDR_TYPE_V4);
        if (t1687.client != NULL) {
            tcp_err(t1687.client, t1687_client_err);
            (void)tcp_connect(t1687.client, &lo, T1687_PORT, t1687_connected);
        }
    }
    lwip_core_unlock(lev);
    uint32_t start = sys_now();
    while (!(t1687.connected && t1687.server != NULL) &&
           (sys_now() - start) < T1687_WAIT_MS) {
        net_poll();
    }
    if (!t1687.connected || t1687.server == NULL) {
        return false;
    }
    /* The whole burst goes out at once, so one loss leaves the rest behind it. */
    lev = lwip_core_lock();
    t1687.client->cwnd = 0xFFFFu;
    t1687.client->ssthresh = 0xFFFFu;
    tcp_nagle_disable(t1687.client);
    lwip_core_unlock(lev);
    return true;
}

/* Sends n more pattern bytes. lose_first clears the IP version of the
 * first segment on the loopback queue: ip4_input drops it (loopback has
 * no checksums to break), and the client sends it again. */
static bool t1687_send(uint32_t n, bool lose_first)
{
    static uint8_t buf[T1687_BURST];
    for (uint32_t i = 0; i < n; i++) {
        buf[i] = t1687_byte(t1687.sent + i);
    }
    sys_prot_t lev = lwip_core_lock();
    ip4_addr_t lo_addr;
    IP4_ADDR(&lo_addr, 127, 0, 0, 1);
    struct netif *lo = ip4_route(&lo_addr);
    bool ok = t1687.client != NULL && lo != NULL && lo->loop_first == NULL &&
              tcp_write(t1687.client, buf, (u16_t)n, TCP_WRITE_FLAG_COPY) == ERR_OK &&
              tcp_output(t1687.client) == ERR_OK && lo->loop_first != NULL;
    if (ok && lose_first) {
        *(uint8_t *)lo->loop_first->payload = 0;
    }
    lwip_core_unlock(lev);
    t1687.sent += ok ? n : 0u;
    return ok;
}

static void t1687_check(const uint8_t *buf, int n)
{
    for (int i = 0; i < n; i++) {
        if (buf[i] != t1687_byte(t1687.got)) {
            t1687.in_order = false;
        }
        t1687.got++;
    }
}

/* Reads in small pieces until `want` bytes in all or the end of the
 * stream, whichever is first. */
static void t1687_read(uint32_t want)
{
    uint8_t buf[700];
    uint32_t start = sys_now();
    while (t1687.got < want && !t1687.eof && (sys_now() - start) < T1687_WAIT_MS) {
        net_poll();
        int n = sshd_test_io_recv(t1687.slot, buf, sizeof(buf));
        t1687.eof = n < 0;
        t1687_check(buf, n);
    }
}

/* Empties the ring without a refill from what waits behind it. */
static void t1687_empty_ring(void)
{
    uint8_t buf[700];
    size_t n;
    while ((n = sshd_test_ring_pop(t1687.slot, buf, sizeof(buf))) > 0u) {
        t1687_check(buf, (int)n);
    }
}

static void t1687_poll_for(uint32_t ms)
{
    uint32_t start = sys_now();
    while ((sys_now() - start) < ms) {
        net_poll();
    }
}

/* A burst with its first segment lost, up to the point where the ring
 * is full and nothing has been read. False if it never filled. */
static bool t1687_lost_segment_burst(void)
{
    if (!t1687_send(T1687_BURST, true)) {
        return false;
    }
    uint32_t start = sys_now();
    while (sshd_test_ring_free(t1687.slot) != 0u && (sys_now() - start) < T1687_WAIT_MS) {
        net_poll();
    }
    return sshd_test_ring_free(t1687.slot) == 0u;
}

/* Bytes the server has not given back to the window. */
static uint32_t t1687_window_held(void)
{
    return (uint32_t)(TCP_WND_MAX(t1687.server) - t1687.server->rcv_wnd);
}

/* Closes everything; returns the lwIP heap still held since open. */
static int32_t t1687_close(void)
{
    sshd_test_close(t1687.slot);
    sys_prot_t lev = lwip_core_lock();
    if (t1687.client != NULL) {
        tcp_abort(t1687.client);    /* runs t1687_client_err */
    }
    if (t1687.listener != NULL) {
        tcp_close(t1687.listener);
    }
    lwip_core_unlock(lev);
    t1687_poll_for(50);
    return (int32_t)((uint32_t)lwip_stats.mem.used - t1687.heap_before);
}

#define T1687_LEAK_MAX  1024    /* less than one held segment */

/* Every byte arrives in order and the window is given back, for the
 * bytes taken only. */
static void test_sshd_rx_chain_larger_than_ring(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    bool open = t1687_open();
    bool filled = open && t1687_lost_segment_burst();
    uint32_t held_full = filled ? t1687_window_held() : 0u;
    if (open) {
        t1687_read(T1687_BURST);
    }
    uint32_t held_end = open ? t1687_window_held() : 0u;
    /* The connection still carries data afterwards. */
    bool more = open && t1687.got == T1687_BURST && t1687_send(3000u, false);
    if (more) {
        t1687_read(T1687_BURST + 3000u);
    }
    uart_printf("[sshd-1687] sent=%u got=%u in_order=%d ring_filled=%d held=%u then %u\n",
                (unsigned)t1687.sent, (unsigned)t1687.got, t1687.in_order ? 1 : 0,
                filled ? 1 : 0, (unsigned)held_full, (unsigned)held_end);
    int32_t leaked = t1687_close();

    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_TRUE_MESSAGE(filled,
        "a chain larger than the ring must be taken in part (#1687)");
    TEST_ASSERT_EQUAL_UINT32(T1687_BURST - (uint32_t)sshd_test_ring_capacity(), held_full);
    TEST_ASSERT_EQUAL_UINT32(0, held_end);
    TEST_ASSERT_TRUE(more);
    TEST_ASSERT_EQUAL_UINT32(T1687_BURST + 3000u, t1687.got);
    TEST_ASSERT_TRUE(t1687.in_order);
    TEST_ASSERT_TRUE(leaked < T1687_LEAK_MAX);
}

/* More data and the peer's FIN arrive while part of a chain waits: all
 * of it is delivered in order, and the end of the stream comes last. */
static void test_sshd_rx_second_chain_and_fin_while_pending(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    bool open = t1687_open();
    bool filled = open && t1687_lost_segment_burst();
    bool second = filled && t1687_send(5000u, false);
    bool refused = false;
    if (second) {
        /* One chain at a time: lwIP has to keep this one. */
        t1687_poll_for(100);
        refused = t1687.server->refused_data != NULL;
        sys_prot_t lev = lwip_core_lock();
        (void)tcp_shutdown(t1687.client, 0, 1);
        lwip_core_unlock(lev);
        t1687_poll_for(100);
        t1687_read(UINT32_MAX);
    }
    int32_t leaked = t1687_close();

    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_TRUE(filled);
    TEST_ASSERT_TRUE(second);
    TEST_ASSERT_TRUE_MESSAGE(refused, "a chain that comes while one waits must be refused");
    TEST_ASSERT_EQUAL_UINT32(T1687_BURST + 5000u, t1687.got);
    TEST_ASSERT_TRUE(t1687.in_order);
    TEST_ASSERT_TRUE_MESSAGE(t1687.eof, "the FIN must reach the reader after the data");
    TEST_ASSERT_TRUE(leaked < T1687_LEAK_MAX);
}

/* fin: the FIN arrives alone, while part of the chain waits. Otherwise
 * the peer resets the connection, and lwIP frees the pcb. */
static void t1687_peer_ends_while_pending(bool fin)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    bool open = t1687_open();
    bool filled = open && t1687_lost_segment_burst();
    bool early_eof = false;
    if (filled) {
        sys_prot_t lev = lwip_core_lock();
        if (fin) {
            (void)tcp_shutdown(t1687.client, 0, 1);
        } else {
            tcp_abort(t1687.client);
        }
        lwip_core_unlock(lev);
        t1687_poll_for(100);
        t1687_empty_ring();
        early_eof = sshd_test_at_eof(t1687.slot);
        t1687_read(UINT32_MAX);
    }
    int32_t leaked = t1687_close();

    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_TRUE(filled);
    TEST_ASSERT_FALSE_MESSAGE(early_eof,
        "an empty ring is not the end while part of a chain waits (#1687)");
    TEST_ASSERT_TRUE_MESSAGE(t1687.got == T1687_BURST,
        "data that arrived before the peer's end must be delivered first (#1687)");
    TEST_ASSERT_TRUE(t1687.in_order);
    TEST_ASSERT_TRUE(t1687.eof);
    TEST_ASSERT_TRUE(leaked < T1687_LEAK_MAX);
}

static void test_sshd_rx_fin_while_pending(void)
{
    t1687_peer_ends_while_pending(true);
}

static void test_sshd_rx_reset_while_pending(void)
{
    t1687_peer_ends_while_pending(false);
}

/* The session closes with part of a chain unread: its memory goes back. */
static void test_sshd_close_frees_pending_chain(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    bool open = t1687_open();
    bool filled = open && t1687_lost_segment_burst();
    int32_t held = (int32_t)((uint32_t)lwip_stats.mem.used - t1687.heap_before);
    int32_t leaked = t1687_close();
    uart_printf("[sshd-1687] lwIP heap held before close %d, after %d\n", (int)held, (int)leaked);

    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_TRUE(filled);
    TEST_ASSERT_TRUE_MESSAGE(held > T1687_LEAK_MAX, "the test must close with data held");
    TEST_ASSERT_TRUE_MESSAGE(leaked < T1687_LEAK_MAX,
        "closing a session must free the chain it had not read (#1687)");
}

/* Let `s` seconds pass for the server's pcb since it last heard from the
 * client, then run lwIP's slow timer (every 500 ms) at least twice. Returns
 * whether the session still counts as open. */
static bool t1695_open_after_silence(struct shell_io *io, uint32_t s)
{
    sys_prot_t lev = lwip_core_lock();
    if (io->is_open(io)) {      /* or the pcb is freed */
        t1687.server->tmr = tcp_ticks - s * 1000u / TCP_SLOW_INTERVAL;
    }
    lwip_core_unlock(lev);
    t1687_poll_for(1500);
    return io->is_open(io);
}

/* A client that is gone without a FIN, while lwIP holds data that the
 * session refused: keepalive ends the session (#1695). It leaves a client
 * that answers alone, and gives up after 735 s without an answer. */
static void test_sshd_keepalive_ends_dead_session(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    /* Round 0: the client's TCP forgets the connection without a word, so
     * the first probe gets a reset. Round 1: the client stays. */
    bool ready[2] = { false, false };
    bool refused = false, early = false, gone_open = true;
    bool alive_probe = false, alive_730 = false, open_740 = true;
    for (int round = 0; round < 2; round++) {
        struct shell_io *io = NULL;
        ready[round] = t1687_open() &&
                       (io = sshd_test_io_create(t1687.slot)) != NULL;
        if (ready[round] && round == 0) {
            ready[0] = t1687_lost_segment_burst() && t1687_send(5000u, false);
            /* Until the server's delayed ACK is out: sent to a client that is
             * gone, it would get the reset before any probe. */
            t1687_poll_for(700);
            refused = ready[0] && t1687.server->refused_data != NULL;
            sys_prot_t lev = lwip_core_lock();
            tcp_abandon(t1687.client, 0);
            lwip_core_unlock(lev);
            early = t1695_open_after_silence(io, 50u);
            gone_open = t1695_open_after_silence(io, 61u);
        } else if (ready[round]) {
            alive_probe = t1695_open_after_silence(io, 61u);
            alive_730 = t1695_open_after_silence(io, 730u);
            open_740 = t1695_open_after_silence(io, 740u);
        }
        if (io != NULL) {
            sshd_test_io_destroy(io);
        }
        (void)t1687_close();
    }
    uart_printf("[sshd-1695] refused=%d; client gone: open after 50 s=%d, 61 s=%d; "
                "client there: open after 61 s=%d, 730 s=%d, 740 s=%d\n",
                refused, early, gone_open, alive_probe, alive_730, open_740);
    TEST_ASSERT_TRUE(ready[0] && ready[1]);
    TEST_ASSERT_TRUE_MESSAGE(refused, "lwIP must hold refused data here");
    TEST_ASSERT_TRUE_MESSAGE(early, "ended before the first probe was due");
    TEST_ASSERT_FALSE_MESSAGE(gone_open,
        "a session whose client is gone must end (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(alive_probe && alive_730,
        "a client that answers must keep its session");
    TEST_ASSERT_FALSE_MESSAGE(open_740,
        "a session without an answer for 735 s must end (#1695)");
}

/* An idle session stays open as long as its client answers the probes: 30
 * minutes of lwIP time, tick by tick, then data goes both ways (#1695). */
static void test_sshd_keepalive_keeps_idle_session(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    const uint32_t ticks = 1800u * 1000u / TCP_SLOW_INTERVAL;
    struct shell_io *io = NULL;
    bool ready = t1687_open() && (io = sshd_test_io_create(t1687.slot)) != NULL;
    uint32_t n = 0, answers = 0;
    while (ready && n < ticks && io->is_open(io)) {
        sys_prot_t lev = lwip_core_lock();
        uint32_t heard = io->is_open(io) ? t1687.server->tmr : 0u;
        tcp_slowtmr();
        n++;
        lwip_core_unlock(lev);
        net_poll();             /* the probe arrives */
        net_poll();             /* and the answer */
        lev = lwip_core_lock();
        if (io->is_open(io) && t1687.server->tmr != heard) {
            answers++;
        }
        lwip_core_unlock(lev);
    }
    bool open = ready && io->is_open(io);
    bool typed = false, shown = false;
    if (open) {
        typed = t1687_send(200u, false);
        t1687_read(200u);
        typed = typed && t1687.got == 200u && t1687.in_order;
        static const char reply[] = "output";
        sys_prot_t lev = lwip_core_lock();
        uint32_t next = t1687.client->rcv_nxt;
        shown = tcp_write(t1687.server, reply, sizeof(reply), TCP_WRITE_FLAG_COPY) == ERR_OK &&
                tcp_output(t1687.server) == ERR_OK;
        lwip_core_unlock(lev);
        t1687_poll_for(100);
        shown = shown && t1687.client->rcv_nxt == next + sizeof(reply);
    }
    if (io != NULL) {
        sshd_test_io_destroy(io);
    }
    (void)t1687_close();
    uart_printf("[sshd-1695] idle: open=%d after %u s, answered probes=%u, typed=%d shown=%d\n",
                open, (unsigned)(n * TCP_SLOW_INTERVAL / 1000u), (unsigned)answers,
                typed, shown);
    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_TRUE_MESSAGE(open,
        "an idle session whose client answers must stay open (#1695)");
    TEST_ASSERT_TRUE_MESSAGE(answers >= 20u, "the client must have answered probes");
    TEST_ASSERT_TRUE_MESSAGE(typed && shown, "the idle session must still work");
}

/* No probe gets through: the session ends after 9 of them, 735 s after the
 * last packet from the client (#1695). The core lock is held throughout, so
 * nothing on the loopback queue is delivered before it is spoiled. */
static void test_sshd_keepalive_gives_up_without_answer(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }
    struct shell_io *io = NULL;
    bool ready = t1687_open() && (io = sshd_test_io_create(t1687.slot)) != NULL;
    uint32_t silent = 0, probes = 0;
    bool open = true;
    if (ready) {
        t1687_poll_for(700);    /* until no ACK is owed */
        sys_prot_t lev = lwip_core_lock();
        ip4_addr_t lo_addr;
        IP4_ADDR(&lo_addr, 127, 0, 0, 1);
        struct netif *lo = ip4_route(&lo_addr);
        const uint32_t heard = t1687.server->tmr;
        while (open && silent < 1000u * 1000u) {
            const struct pbuf *last = lo->loop_last;
            tcp_slowtmr();
            silent = (tcp_ticks - heard) * TCP_SLOW_INTERVAL;
            open = io->is_open(io);
            if (open && lo->loop_last != last) {
                probes++;
            }
            for (struct pbuf *p = lo->loop_first; p != NULL; p = p->next) {
                *(uint8_t *)p->payload = 0;     /* no IP version: dropped */
            }
        }
        lwip_core_unlock(lev);
    }
    if (io != NULL) {
        sshd_test_io_destroy(io);
    }
    (void)t1687_close();
    uart_printf("[sshd-1695] silent: open=%d after %u ms, unanswered probes=%u\n",
                open, (unsigned)silent, (unsigned)probes);
    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_FALSE_MESSAGE(open,
        "a session whose client does not answer must end (#1695)");
    TEST_ASSERT_EQUAL_UINT32(9, probes);
    TEST_ASSERT_TRUE_MESSAGE(silent >= 735000u && silent <= 736000u,
        "it must end 735 s after the last packet");
}
#endif /* NET_SSHD */

/*
 * Test (#1065): every in-tree lwIP raw-API path holds the core lock.
 *
 * lwIP calls LWIP_ASSERT_CORE_LOCKED() at each raw-API entry; once
 * armed, lwip_core_assert_locked() counts calls made with IRQs
 * unmasked or off CPU 0. Production arms it when net_pump starts; the
 * test kernel has no net_pump, so arm it here around the call sites
 * that run from preemptible task context: net_poll (driver ops,
 * input, timers, TX drains), the telnetd and telemetry listener
 * start/stop paths, and net_ping. A site that drops the lock bumps
 * the counter. The second half proves the hook is wired at all: a
 * bare tcp_new() with IRQs unmasked must be counted.
 */
#include "lwip/tcp.h"

static bool test_irqs_unmasked(void)
{
    uint64_t flags;
#if defined(PLATFORM_X86_64)
    __asm__ volatile("pushfq; pop %0" : "=r"(flags) :: "memory");
    return (flags & (1u << 9)) != 0;
#else
    __asm__ volatile("mrs %0, daif" : "=r"(flags) :: "memory");
    return (flags & (1u << 7)) == 0;
#endif
}

static void test_lwip_core_lock_held_by_task_context_paths(void)
{
    if (!net_is_up()) {
        TEST_IGNORE_MESSAGE(NET_NOT_UP_SKIP);
        return;
    }

    lwip_core_check_arm(true);
    uint32_t base = lwip_core_violation_count();

    for (int i = 0; i < 8; i++) {
        net_poll();
    }
    TEST_ASSERT_EQUAL_INT(0, tcp_shell_server_start(2325));
    tcp_shell_server_stop();
    TEST_ASSERT_EQUAL_INT(0, tcp_telemetry_server_start(0));
    tcp_telemetry_server_stop();
    (void)net_ping(net_ip4_addr(10, 0, 2, 2), 7, NULL, NULL);
    for (int i = 0; i < 4; i++) {
        net_poll();
    }

    uint32_t after_locked = lwip_core_violation_count();

    /* Negative control: an unlocked raw-API call must be counted.
     * Only meaningful when this task runs with IRQs unmasked, which
     * is the case on every build since #1047. */
    bool unmasked = test_irqs_unmasked();
    struct tcp_pcb *pcb = tcp_new();
    uint32_t after_unlocked = lwip_core_violation_count();
    if (pcb) {
        sys_prot_t lev = lwip_core_lock();
        tcp_abort(pcb);
        lwip_core_unlock(lev);
    }

    lwip_core_check_arm(false);

    TEST_ASSERT_MESSAGE(after_locked == base,
        "an lwIP raw-API call ran without lwip_core_lock (#1065)");
    if (unmasked) {
        TEST_ASSERT_MESSAGE(after_unlocked > after_locked,
            "LWIP_ASSERT_CORE_LOCKED hook did not count an unlocked tcp_new()");
    }
}

#endif /* ENABLE_NETWORKING */

/* ============================================================================
 * Test Suite Entry Point
 * ============================================================================ */

int test_suite_net(void)
{
#if defined(ENABLE_NETWORKING)
    UNITY_BEGIN();

    /* IP address utility tests */
    RUN_TEST(test_net_ip4_addr_basic);
    RUN_TEST(test_net_ip4_addr_edge_cases);
    RUN_TEST(test_net_ip_to_str_basic);
    RUN_TEST(test_net_ip_to_str_edge_cases);
    RUN_TEST(test_net_str_to_ip_valid);
    RUN_TEST(test_net_str_to_ip_invalid);
    RUN_TEST(test_net_ip_roundtrip);

    /* Error code tests (#213) */
    RUN_TEST(test_net_strerror_coverage);
    RUN_TEST(test_net_init_failure_code);
    RUN_TEST(test_net_error_codes_are_negative);

    /* Network state tests */
    RUN_TEST(test_net_is_up_before_init);
    RUN_TEST(test_net_get_info_not_initialized);
    RUN_TEST(test_net_get_info_null_pointer);
    RUN_TEST(test_net_commands_without_init);

    /* Statistics tests */
    RUN_TEST(test_net_get_stats_safety);
    RUN_TEST(test_net_watchdog_get_null_safe);
    RUN_TEST(test_net_watchdog_initial_state);
    RUN_TEST(test_net_watchdog_threshold_clamps);
    RUN_TEST(test_tcp_shell_server_get_stats_null_safe);
    RUN_TEST(test_tcp_shell_server_stats_invariants);
    RUN_TEST(test_tcp_shell_server_note_session_pair);
    RUN_TEST(test_shell_io_tcp_write_buf_timeout);
    RUN_TEST(test_shell_io_tcp_close_settling);
    RUN_TEST(test_shell_io_tcp_read_buf_drains_ring);
    RUN_TEST(test_shell_io_tcp_read_buf_handles_wrap);
    RUN_TEST(test_shell_io_tcp_write_raw_iac_stuffing);
    RUN_TEST(test_tcp_shell_no_false_leak_over_50_close_cycles);
    RUN_TEST(test_net_stats_initial_values);

    /* lwIP RNG / lwip_rand_seed (DTB-driven entropy seeding) */
    RUN_TEST(test_lwip_rand_seed_changes_output);
    RUN_TEST(test_lwip_rand_seed_null_or_zero_len_does_not_crash);
    RUN_TEST(test_lwip_rand_seed_different_inputs_diverge);

    /* Virtqueue descriptor ring tests (MMIO driver, QEMU_VIRT only) */
#if defined(PLATFORM_QEMU_VIRT)
    RUN_TEST(test_virtqueue_add_buf_basic);
    RUN_TEST(test_virtqueue_add_buf_read_only);
    RUN_TEST(test_virtqueue_add_buf_exhaustion);
    RUN_TEST(test_virtqueue_avail_idx_beyond_size);
    RUN_TEST(test_virtqueue_get_buf_empty);
    RUN_TEST(test_virtqueue_get_buf_returns_device_len);
    RUN_TEST(test_virtqueue_add_two_distinct_buffers);
#endif

    /* Live integration tests against QEMU's virtio-net device.
     * Order: driver_registered → init_live → poll → DHCP → driver_tx. */
    RUN_TEST(test_net_driver_registered);
    RUN_TEST(test_net_init_live);
    RUN_TEST(test_net_poll_after_init);
    RUN_TEST(test_net_auto_dhcp_at_boot);
    RUN_TEST(test_net_dhcp_binds);
    RUN_TEST(test_net_dhcp_bind_notification);
    RUN_TEST(test_net_dhcp_fallback_uses_last_static_address);
    RUN_TEST(test_net_dhcp_fallback);
    RUN_TEST(test_net_link_wrapper_uses_wrapped_slot);
    RUN_TEST(test_net_dhcp_fallback_while_link_down);
    RUN_TEST(test_net_dhcp_duplicate_request_preserves_timeout);
    RUN_TEST(test_net_boot_deferred_dhcp_waits_for_real_start);
    RUN_TEST(test_net_dhcp_start_failure_clears_pending_state);
    RUN_TEST(test_net_dhcp_link_drop_restarts_timeout);
    RUN_TEST(test_net_driver_tx);
    RUN_TEST(test_net_driver_has_tx_reap);
    /* #581 regression — runs while the live driver is up so net_poll
     * actually invokes the wrapper recv. Must be BEFORE the
     * not-initialized teardown block at the end of the suite. */
    RUN_TEST(test_net_rx_burst_uses_pbuf_pool_not_heap);
    /* #581 throughput follow-up: drain-loop semantics. Must run
     * while the live driver is up so net_poll's single invocation
     * actually reaches the wrapper recv. */
    RUN_TEST(test_net_poll_drains_all_buffered_frames);
    RUN_TEST(test_net_rx_direct_path);
    /* #585 follow-up: chained-pbuf assembly when frame > pool slot
     * size. Goes through net_test_inject_rx_frame to bypass the
     * 1536 B rx_packet_buf cap. */
    RUN_TEST(test_net_rx_chained_pbuf_assembly);
    RUN_TEST(test_net_send_returns_quickly);
    RUN_TEST(test_net_send_oversized_rejected);
    RUN_TEST(test_net_send_pool_exhaustion);
    RUN_TEST(test_net_burst_8_sends_async);
#if defined(PLATFORM_QEMU_VIRT)
    RUN_TEST(test_net_irq_handler_registered);
    RUN_TEST(test_net_irq_handler_drains_tx);
    RUN_TEST(test_net_mmio_watchdog_quiet);
    RUN_TEST(test_net_mmio_watchdog_fires_on_stall);
#endif
#if defined(PLATFORM_X86_64)
    RUN_TEST(test_net_pci_high_bar_mapped);
    RUN_TEST(test_net_msix_enabled);
    RUN_TEST(test_net_msix_vector_is_in_range);
    RUN_TEST(test_net_msix_handler_drains_tx);
    RUN_TEST(test_net_pci_watchdog_quiet);
    RUN_TEST(test_net_pci_watchdog_fires_on_stall);
#endif
    RUN_TEST(test_net_rx_no_buffers_clean);
    /* #609: net_shutdown / net_init cycle. Destructive — tears down
     * the netif and re-initializes it. Must run LAST among the
     * "live driver" tests so any subtle state-after-restart
     * differences don't leak into other tests' expectations. */
    RUN_TEST(test_net_shutdown_then_init_succeeds);
    /* PR #630: net_shutdown must clear in-tree listeners' static
     * `listen_pcb` pointers. Same destructive shape as the test
     * above — runs after it for the same reason. */
    RUN_TEST(test_net_shutdown_clears_in_tree_listeners);
    /* #1415: listeners across net restart (loopback probes). */
    RUN_TEST(test_net_restart_each_service_accepts);
    RUN_TEST(test_net_restart_then_sshd_stop_keeps_other_listeners);
    RUN_TEST(test_net_shutdown_leaves_unowned_listener_open);
#if defined(NET_SSHD)
    RUN_TEST(test_sshd_rx_chain_larger_than_ring);
    RUN_TEST(test_sshd_rx_second_chain_and_fin_while_pending);
    RUN_TEST(test_sshd_rx_fin_while_pending);
    RUN_TEST(test_sshd_rx_reset_while_pending);
    RUN_TEST(test_sshd_close_frees_pending_chain);
    RUN_TEST(test_sshd_keepalive_ends_dead_session);
    RUN_TEST(test_sshd_keepalive_keeps_idle_session);
    RUN_TEST(test_sshd_keepalive_gives_up_without_answer);
#endif
    RUN_TEST(test_lwip_core_lock_held_by_task_context_paths);

    return UNITY_END();
#else
    /* Networking not available on this platform */
    return 0;
#endif
}
