/*
 * test_rtl8168_ring.c - RTL8168 descriptor ring logic (#25).
 *
 * Pure-logic tests for kernel/drivers/eth_rtl8169_ring.h: descriptor
 * layout and bit values (pinned against Realtek's 8168 layout in
 * ~/slmos-ref/linux/linux-r8169-main.c), ring index and ownership
 * handling, RingEnd on the last slot, and wraparound of both the slot
 * and the free-running uint32_t counters.
 *
 * The header is written as part of the RTL8168 driver work (#25 C2).
 * Until it exists, every test here reports as ignored with a "pending"
 * message, so the suite builds and the count of pending tests shows in
 * the summary. The proposed interface is in
 * docs/evidence/nic-25/slmos/c5/eth_rtl8169_ring.h.draft.
 */

#include "unity.h"
#include "test_harness.h"

#include <stdint.h>
#include <stddef.h>

#if defined(__has_include)
#if __has_include("../drivers/eth_rtl8169_ring.h")
#include "../drivers/eth_rtl8169_ring.h"
#define RTL_RING_HEADER_PRESENT 1
#endif
#endif

/* Every test; the pending stubs below are generated from this list. */
#define RTL_RING_TESTS(X)                          \
    X(test_rtl_desc_layout_matches_realtek)        \
    X(test_rtl_ring_init_rejects_bad_args)         \
    X(test_rtl_ring_init_sets_ring_end_on_last)    \
    X(test_rtl_tx_post_builds_owned_descriptor)    \
    X(test_rtl_tx_post_rejects_bad_length)         \
    X(test_rtl_tx_full_ring_refuses_post)          \
    X(test_rtl_tx_reap_stops_at_owned)             \
    X(test_rtl_tx_slot_wraps_and_keeps_ring_end)   \
    X(test_rtl_tx_counter_wraparound)              \
    X(test_rtl_rx_fill_arms_every_slot)            \
    X(test_rtl_rx_poll_none_while_owned)           \
    X(test_rtl_rx_poll_ok_strips_fcs_and_rearms)   \
    X(test_rtl_rx_poll_error_and_fragment)         \
    X(test_rtl_rx_poll_short_length_is_error)      \
    X(test_rtl_rx_slot_wraps_and_keeps_ring_end)

#ifdef RTL_RING_HEADER_PRESENT

#define RING_N 8u

static struct rtl_desc ring_mem[RING_N] __attribute__((aligned(256)));
static struct rtl_ring ring;

static void ring_setup(void)
{
    TEST_ASSERT_EQUAL_INT(0, rtl_ring_init(&ring, ring_mem, RING_N));
}

static void test_rtl_desc_layout_matches_realtek(void)
{
    TEST_ASSERT_EQUAL_UINT(16, (unsigned)sizeof(struct rtl_desc));
    TEST_ASSERT_EQUAL_UINT(0, (unsigned)offsetof(struct rtl_desc, opts1));
    TEST_ASSERT_EQUAL_UINT(4, (unsigned)offsetof(struct rtl_desc, opts2));
    TEST_ASSERT_EQUAL_UINT(8, (unsigned)offsetof(struct rtl_desc, addr));
    /* enum rtl_desc_bit / rtl_rx_desc_bit values in r8169_main.c. */
    TEST_ASSERT_EQUAL_HEX32(0x80000000u, RTL_DESC_OWN);
    TEST_ASSERT_EQUAL_HEX32(0x40000000u, RTL_DESC_RING_END);
    TEST_ASSERT_EQUAL_HEX32(0x20000000u, RTL_DESC_FIRST_FRAG);
    TEST_ASSERT_EQUAL_HEX32(0x10000000u, RTL_DESC_LAST_FRAG);
    TEST_ASSERT_EQUAL_HEX32(0x00003FFFu, RTL_RX_LEN_MASK);
    TEST_ASSERT_EQUAL_HEX32(0x00200000u, RTL_RX_RES);
    TEST_ASSERT_EQUAL_HEX32(0x00400000u, RTL_RX_RWT);
    TEST_ASSERT_EQUAL_HEX32(0x00100000u, RTL_RX_RUNT);
    TEST_ASSERT_EQUAL_HEX32(0x00080000u, RTL_RX_CRC);
}

static void test_rtl_ring_init_rejects_bad_args(void)
{
    struct rtl_ring r;
    TEST_ASSERT_EQUAL_INT(-1, rtl_ring_init(NULL, ring_mem, RING_N));
    TEST_ASSERT_EQUAL_INT(-1, rtl_ring_init(&r, NULL, RING_N));
    TEST_ASSERT_EQUAL_INT(-1, rtl_ring_init(&r, ring_mem, 0));
    TEST_ASSERT_EQUAL_INT(-1, rtl_ring_init(&r, ring_mem, 1));
    TEST_ASSERT_EQUAL_INT(-1, rtl_ring_init(&r, ring_mem, 6));      /* not 2^n */
    TEST_ASSERT_EQUAL_INT(-1, rtl_ring_init(&r, ring_mem, RTL_RING_MAX * 2u));
    /* Descriptor base must be 256-byte aligned (TxDescStartAddr). */
    TEST_ASSERT_EQUAL_INT(-1, rtl_ring_init(&r, &ring_mem[1], 4));
    TEST_ASSERT_EQUAL_INT(0, rtl_ring_init(&r, ring_mem, 2));
}

static void test_rtl_ring_init_sets_ring_end_on_last(void)
{
    for (uint32_t i = 0; i < RING_N; i++) {
        ring_mem[i].opts1 = 0xFFFFFFFFu;
        ring_mem[i].opts2 = 0xFFFFFFFFu;
        ring_mem[i].addr = ~0ull;
    }
    ring_setup();
    for (uint32_t i = 0; i < RING_N - 1u; i++) {
        TEST_ASSERT_EQUAL_HEX32(0, ring_mem[i].opts1);
        TEST_ASSERT_EQUAL_HEX32(0, ring_mem[i].opts2);
        TEST_ASSERT_EQUAL_HEX64(0, ring_mem[i].addr);
    }
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_RING_END, ring_mem[RING_N - 1u].opts1);
    TEST_ASSERT_EQUAL_UINT32(0, ring.cur);
    TEST_ASSERT_EQUAL_UINT32(0, ring.dirty);
    TEST_ASSERT_EQUAL_UINT32(RING_N, rtl_tx_slots_avail(&ring));
}

static void test_rtl_tx_post_builds_owned_descriptor(void)
{
    ring_setup();
    TEST_ASSERT_EQUAL_INT(0, rtl_tx_post(&ring, 0x12345678000ull, 60, 0xABCD));
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG | 60u,
                            ring_mem[0].opts1);
    TEST_ASSERT_EQUAL_HEX32(0xABCD, ring_mem[0].opts2);
    TEST_ASSERT_EQUAL_HEX64(0x12345678000ull, ring_mem[0].addr);
    TEST_ASSERT_EQUAL_UINT32(1, ring.cur);
    TEST_ASSERT_EQUAL_UINT32(RING_N - 1u, rtl_tx_slots_avail(&ring));
    /* Untouched neighbour stays host-owned and empty. */
    TEST_ASSERT_EQUAL_HEX32(0, ring_mem[1].opts1);
}

static void test_rtl_tx_post_rejects_bad_length(void)
{
    ring_setup();
    TEST_ASSERT_EQUAL_INT(-1, rtl_tx_post(&ring, 0x1000, 0, 0));
    TEST_ASSERT_EQUAL_INT(-1, rtl_tx_post(&ring, 0x1000, RTL_TX_LEN_MASK + 1u, 0));
    TEST_ASSERT_EQUAL_UINT32(0, ring.cur);
    TEST_ASSERT_EQUAL_HEX32(0, ring_mem[0].opts1);
    TEST_ASSERT_EQUAL_INT(0, rtl_tx_post(&ring, 0x1000, 1514, 0));
}

static void test_rtl_tx_full_ring_refuses_post(void)
{
    ring_setup();
    for (uint32_t i = 0; i < RING_N; i++) {
        TEST_ASSERT_EQUAL_INT((int)i, rtl_tx_post(&ring, 0x1000u * i, 64, 0));
    }
    TEST_ASSERT_EQUAL_UINT32(0, rtl_tx_slots_avail(&ring));
    TEST_ASSERT_EQUAL_INT(-1, rtl_tx_post(&ring, 0x9000, 64, 0));
    TEST_ASSERT_EQUAL_UINT32(RING_N, ring.cur);
    /* Slot 0 (still owned by the NIC) was not overwritten. */
    TEST_ASSERT_EQUAL_HEX64(0, ring_mem[0].addr);
}

static void test_rtl_tx_reap_stops_at_owned(void)
{
    ring_setup();
    for (uint32_t i = 0; i < 4u; i++) {
        TEST_ASSERT_TRUE(rtl_tx_post(&ring, 0x1000u * (i + 1u), 64, 0) >= 0);
    }
    TEST_ASSERT_EQUAL_UINT32(0, rtl_tx_reap(&ring));     /* all still owned */
    /* The NIC completes 0 and 2, not 1: reap must stop at 1. */
    ring_mem[0].opts1 &= ~RTL_DESC_OWN;
    ring_mem[2].opts1 &= ~RTL_DESC_OWN;
    TEST_ASSERT_EQUAL_UINT32(1, rtl_tx_reap(&ring));
    TEST_ASSERT_EQUAL_UINT32(1, ring.dirty);
    ring_mem[1].opts1 &= ~RTL_DESC_OWN;
    TEST_ASSERT_EQUAL_UINT32(2, rtl_tx_reap(&ring));
    TEST_ASSERT_EQUAL_UINT32(3, ring.dirty);
    ring_mem[3].opts1 &= ~RTL_DESC_OWN;
    TEST_ASSERT_EQUAL_UINT32(1, rtl_tx_reap(&ring));
    /* Never reaps past cur, even over host-owned stale slots. */
    TEST_ASSERT_EQUAL_UINT32(0, rtl_tx_reap(&ring));
    TEST_ASSERT_EQUAL_UINT32(ring.cur, ring.dirty);
    TEST_ASSERT_EQUAL_UINT32(RING_N, rtl_tx_slots_avail(&ring));
}

static void test_rtl_tx_slot_wraps_and_keeps_ring_end(void)
{
    ring_setup();
    for (uint32_t i = 0; i < RING_N + 3u; i++) {
        int slot = rtl_tx_post(&ring, 0x1000u * i, 100u + i, 0);
        TEST_ASSERT_EQUAL_INT((int)(i % RING_N), slot);
        uint32_t o = ring_mem[slot].opts1;
        TEST_ASSERT_TRUE((o & RTL_DESC_OWN) != 0u);
        if ((uint32_t)slot == RING_N - 1u) {
            TEST_ASSERT_TRUE((o & RTL_DESC_RING_END) != 0u);
        } else {
            TEST_ASSERT_TRUE((o & RTL_DESC_RING_END) == 0u);
        }
        TEST_ASSERT_EQUAL_UINT32(100u + i, o & RTL_TX_LEN_MASK);
        ring_mem[slot].opts1 = o & ~RTL_DESC_OWN;          /* NIC done */
        TEST_ASSERT_EQUAL_UINT32(1, rtl_tx_reap(&ring));
    }
    TEST_ASSERT_EQUAL_UINT32(RING_N + 3u, ring.cur);
}

static void test_rtl_tx_counter_wraparound(void)
{
    ring_setup();
    ring.cur = 0xFFFFFFFEu;
    ring.dirty = 0xFFFFFFFEu;
    TEST_ASSERT_EQUAL_UINT32(RING_N, rtl_tx_slots_avail(&ring));
    /* 0xFFFFFFFE & 7 = 6, then 7, 0, 1 across the uint32_t wrap. */
    TEST_ASSERT_EQUAL_INT(6, rtl_tx_post(&ring, 0x1000, 64, 0));
    TEST_ASSERT_EQUAL_INT(7, rtl_tx_post(&ring, 0x2000, 64, 0));
    TEST_ASSERT_EQUAL_INT(0, rtl_tx_post(&ring, 0x3000, 64, 0));
    TEST_ASSERT_EQUAL_INT(1, rtl_tx_post(&ring, 0x4000, 64, 0));
    TEST_ASSERT_EQUAL_UINT32(2, ring.cur);
    TEST_ASSERT_EQUAL_UINT32(RING_N - 4u, rtl_tx_slots_avail(&ring));
    for (uint32_t s = 0; s < RING_N; s++) {
        ring_mem[s].opts1 &= ~RTL_DESC_OWN;
    }
    TEST_ASSERT_EQUAL_UINT32(4, rtl_tx_reap(&ring));
    TEST_ASSERT_EQUAL_UINT32(2, ring.dirty);
    TEST_ASSERT_EQUAL_UINT32(RING_N, rtl_tx_slots_avail(&ring));
}

#define RX_BUF  2048u
#define RX_BASE 0x80000000ull

static void rx_setup(void)
{
    ring_setup();
    rtl_rx_fill(&ring, RX_BASE, RX_BUF, RX_BUF);
}

/* The NIC writes a received frame into the slot and hands it back. */
static void nic_receive(uint32_t slot, uint32_t opts1_bits)
{
    uint32_t eor = ring_mem[slot].opts1 & RTL_DESC_RING_END;
    ring_mem[slot].opts1 = eor | opts1_bits;
}

static void test_rtl_rx_fill_arms_every_slot(void)
{
    rx_setup();
    for (uint32_t i = 0; i < RING_N; i++) {
        uint32_t want = RTL_DESC_OWN | RX_BUF;
        if (i == RING_N - 1u) {
            want |= RTL_DESC_RING_END;
        }
        TEST_ASSERT_EQUAL_HEX32(want, ring_mem[i].opts1);
        TEST_ASSERT_EQUAL_HEX32(0, ring_mem[i].opts2);
        TEST_ASSERT_EQUAL_HEX64(RX_BASE + (uint64_t)i * RX_BUF, ring_mem[i].addr);
    }
}

static void test_rtl_rx_poll_none_while_owned(void)
{
    uint32_t len = 99, status = 0;
    rx_setup();
    TEST_ASSERT_EQUAL_INT(RTL_RX_NONE, rtl_rx_poll(&ring, &len, &status));
    TEST_ASSERT_EQUAL_UINT32(0, len);
    TEST_ASSERT_TRUE((status & RTL_DESC_OWN) != 0u);
    TEST_ASSERT_EQUAL_UINT32(0, ring.cur);   /* poll never consumes */
}

static void test_rtl_rx_poll_ok_strips_fcs_and_rearms(void)
{
    uint32_t len = 0, status = 0;
    rx_setup();
    nic_receive(0, RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG | 64u);
    ring_mem[0].opts2 = 0x1234;              /* NIC-written VLAN info */
    TEST_ASSERT_EQUAL_INT(RTL_RX_OK, rtl_rx_poll(&ring, &len, &status));
    TEST_ASSERT_EQUAL_UINT32(60, len);       /* 64 minus 4-byte FCS */
    TEST_ASSERT_EQUAL_UINT32(0, ring.cur);
    TEST_ASSERT_EQUAL_UINT32(0, rtl_rx_release(&ring, 0xC0000000ull, RX_BUF));
    TEST_ASSERT_EQUAL_HEX32(RTL_DESC_OWN | RX_BUF, ring_mem[0].opts1);
    TEST_ASSERT_EQUAL_HEX32(0, ring_mem[0].opts2);
    TEST_ASSERT_EQUAL_HEX64(0xC0000000ull, ring_mem[0].addr);
    TEST_ASSERT_EQUAL_UINT32(1, ring.cur);
    TEST_ASSERT_EQUAL_INT(RTL_RX_NONE, rtl_rx_poll(&ring, &len, &status));
}

static void test_rtl_rx_poll_error_and_fragment(void)
{
    uint32_t len = 0, status = 0;
    rx_setup();
    nic_receive(0, RTL_RX_RES | RTL_RX_CRC | RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG | 64u);
    TEST_ASSERT_EQUAL_INT(RTL_RX_ERR, rtl_rx_poll(&ring, &len, &status));
    TEST_ASSERT_EQUAL_UINT32(0, len);
    TEST_ASSERT_TRUE((status & RTL_RX_CRC) != 0u);
    (void)rtl_rx_release(&ring, RX_BASE, RX_BUF);
    nic_receive(1, RTL_DESC_FIRST_FRAG | 2048u);        /* no LastFrag */
    TEST_ASSERT_EQUAL_INT(RTL_RX_FRAG, rtl_rx_poll(&ring, &len, &status));
    (void)rtl_rx_release(&ring, RX_BASE + RX_BUF, RX_BUF);
    nic_receive(2, RTL_DESC_LAST_FRAG | 100u);          /* no FirstFrag */
    TEST_ASSERT_EQUAL_INT(RTL_RX_FRAG, rtl_rx_poll(&ring, &len, &status));
}

static void test_rtl_rx_poll_short_length_is_error(void)
{
    uint32_t len = 0, status = 0;
    rx_setup();
    nic_receive(0, RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG | 3u);
    TEST_ASSERT_EQUAL_INT(RTL_RX_ERR, rtl_rx_poll(&ring, &len, &status));
    TEST_ASSERT_EQUAL_UINT32(0, len);
}

static void test_rtl_rx_slot_wraps_and_keeps_ring_end(void)
{
    uint32_t len = 0, status = 0;
    rx_setup();
    for (uint32_t i = 0; i < RING_N + 2u; i++) {
        uint32_t slot = i % RING_N;
        nic_receive(slot, RTL_DESC_FIRST_FRAG | RTL_DESC_LAST_FRAG | (100u + i));
        TEST_ASSERT_EQUAL_INT(RTL_RX_OK, rtl_rx_poll(&ring, &len, &status));
        TEST_ASSERT_EQUAL_UINT32(96u + i, len);
        TEST_ASSERT_EQUAL_UINT32(slot, rtl_rx_release(&ring, RX_BASE, RX_BUF));
        uint32_t want = RTL_DESC_OWN | RX_BUF;
        if (slot == RING_N - 1u) {
            want |= RTL_DESC_RING_END;
        }
        TEST_ASSERT_EQUAL_HEX32(want, ring_mem[slot].opts1);
    }
    TEST_ASSERT_EQUAL_UINT32(RING_N + 2u, ring.cur);
}

#else /* !RTL_RING_HEADER_PRESENT */

#define RTL_RING_PENDING(name)                                                     \
    static void name(void)                                                         \
    {                                                                              \
        TEST_IGNORE_MESSAGE("pending #25 C2: kernel/drivers/eth_rtl8169_ring.h");  \
    }
RTL_RING_TESTS(RTL_RING_PENDING)
#undef RTL_RING_PENDING

#endif /* RTL_RING_HEADER_PRESENT */

/* Plain RUN_TEST lines (not the X-macro) so scripts/gen-test-index.py
 * indexes the names for the boot-test filter. A name here without an
 * entry in RTL_RING_TESTS fails to build while the header is pending. */
int test_suite_rtl8168_ring(void)
{
    UnityBegin("test_rtl8168_ring.c");
    RUN_TEST(test_rtl_desc_layout_matches_realtek);
    RUN_TEST(test_rtl_ring_init_rejects_bad_args);
    RUN_TEST(test_rtl_ring_init_sets_ring_end_on_last);
    RUN_TEST(test_rtl_tx_post_builds_owned_descriptor);
    RUN_TEST(test_rtl_tx_post_rejects_bad_length);
    RUN_TEST(test_rtl_tx_full_ring_refuses_post);
    RUN_TEST(test_rtl_tx_reap_stops_at_owned);
    RUN_TEST(test_rtl_tx_slot_wraps_and_keeps_ring_end);
    RUN_TEST(test_rtl_tx_counter_wraparound);
    RUN_TEST(test_rtl_rx_fill_arms_every_slot);
    RUN_TEST(test_rtl_rx_poll_none_while_owned);
    RUN_TEST(test_rtl_rx_poll_ok_strips_fcs_and_rearms);
    RUN_TEST(test_rtl_rx_poll_error_and_fragment);
    RUN_TEST(test_rtl_rx_poll_short_length_is_error);
    RUN_TEST(test_rtl_rx_slot_wraps_and_keeps_ring_end);
    return UnityEnd();
}
