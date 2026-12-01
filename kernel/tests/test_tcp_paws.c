/*
 * test_tcp_paws.c - RFC 7323 PAWS test used by the lwIP patch (#25,
 * kernel/include/tcp_paws.h), and the build-time settings that make
 * timestamps and the 1 MiB window take effect in the gigabit profile.
 */
#include "unity.h"
#include "test_harness.h"
#include "../include/tcp_paws.h"
#include "lwip/opt.h"
#include "lwip/tcp.h"

#include <stdint.h>

static void test_newer_or_equal_tsval_passes(void)
{
    TEST_ASSERT_EQUAL_INT(0, slm_tcp_paws_reject(1000, 1000, 5, 0));
    TEST_ASSERT_EQUAL_INT(0, slm_tcp_paws_reject(1001, 1000, 5, 0));
    /* Across the 2^32 wrap: 5 is newer than 0xFFFFFFF0. */
    TEST_ASSERT_EQUAL_INT(0, slm_tcp_paws_reject(5u, 0xFFFFFFF0u, 5, 0));
}

static void test_older_tsval_is_rejected(void)
{
    TEST_ASSERT_EQUAL_INT(1, slm_tcp_paws_reject(999, 1000, 5, 0));
    /* Older across the wrap: 0xFFFFFFF0 is older than 5. */
    TEST_ASSERT_EQUAL_INT(1, slm_tcp_paws_reject(0xFFFFFFF0u, 5u, 5, 0));
    /* An old duplicate from the previous sequence wrap, ~34 s earlier at
     * 1 Gb/s with a 1 ms TSval clock. */
    TEST_ASSERT_EQUAL_INT(1, slm_tcp_paws_reject(100000u - 34000u, 100000u, 200000u, 199990u));
}

static void test_stale_ts_recent_is_ignored(void)
{
    /* TS.Recent set more than 24 days ago no longer rejects anything. */
    uint32_t set_at = 1000;
    TEST_ASSERT_EQUAL_INT(1, slm_tcp_paws_reject(5, 10, set_at + SLM_PAWS_IDLE_MS, set_at));
    TEST_ASSERT_EQUAL_INT(0, slm_tcp_paws_reject(5, 10, set_at + SLM_PAWS_IDLE_MS + 1, set_at));
}

static void test_gigabit_profile_settings(void)
{
#if defined(PLATFORM_QEMU_VIRT) || defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_INT(1, LWIP_TCP_TIMESTAMPS);
    TEST_ASSERT_TRUE(TCP_WND >= 1048576);
    TEST_ASSERT_TRUE(TCP_SND_BUF >= 1048576);
    TEST_ASSERT_TRUE(TCP_WND <= (0xFFFFu << TCP_RCV_SCALE));
    TEST_ASSERT_TRUE(TCP_OOSEQ_MAX_PBUFS < PBUF_POOL_SIZE);
#else
    TEST_IGNORE_MESSAGE("default profile: timestamps and the 1 MiB window are gigabit-only");
#endif
}

/* LWIP_CHKSUM (kernel/net/slm_chksum.c): the 64-bit routine returns the
 * same value as lwIP's algorithm 2 for every length and start alignment. */
extern uint16_t slm_chksum_ref(const void *dataptr, int len);
extern uint16_t slm_chksum_fast(const void *dataptr, int len);

static void test_chksum_fast_matches_reference(void)
{
    static uint8_t buf[1600];
    uint32_t x = 0x12345678u;
    for (size_t i = 0; i < sizeof(buf); i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        buf[i] = (uint8_t)x;
    }
    for (int off = 0; off < 8; off++) {
        for (int len = 0; len <= 300; len++) {
            TEST_ASSERT_EQUAL_HEX16(slm_chksum_ref(buf + off, len),
                                    slm_chksum_fast(buf + off, len));
        }
        TEST_ASSERT_EQUAL_HEX16(slm_chksum_ref(buf + off, 1500),
                                slm_chksum_fast(buf + off, 1500));
    }
    /* All-ones data exercises the carry folding. */
    static uint8_t ff[1500];
    for (size_t i = 0; i < sizeof(ff); i++) {
        ff[i] = 0xFF;
    }
    TEST_ASSERT_EQUAL_HEX16(slm_chksum_ref(ff, 1500), slm_chksum_fast(ff, 1500));
    TEST_ASSERT_EQUAL_HEX16(slm_chksum_ref(ff + 1, 1499), slm_chksum_fast(ff + 1, 1499));
    /* RFC 1071 section 3 example: 00 01 f2 03 f4 f5 f6 f7 sums to 0xddf2
     * in network order; lwIP's routine returns it in host order. */
    static const uint8_t rfc[8] = { 0x00, 0x01, 0xf2, 0x03, 0xf4, 0xf5, 0xf6, 0xf7 };
    uint16_t s = slm_chksum_fast(rfc, 8);
    uint8_t b[2];
    __builtin_memcpy(b, &s, 2);
    TEST_ASSERT_EQUAL_HEX8(0xdd, b[0]);
    TEST_ASSERT_EQUAL_HEX8(0xf2, b[1]);
}

/* slm_memcpy (lwIP MEMCPY, bulk store): byte-exact for every length and
 * source/destination misalignment, and it touches nothing outside. */
extern void *slm_memcpy(void *dst, const void *src, size_t n);

static void test_fast_copy_exact(void)
{
    static uint8_t src[300], dst[320];
    for (size_t i = 0; i < sizeof(src); i++) {
        src[i] = (uint8_t)(i * 31 + 7);
    }
    for (int so = 0; so < 8; so++) {
        for (int doff = 0; doff < 8; doff++) {
            for (int n = 0; n <= 200; n += (n < 40 ? 1 : 13)) {
                for (size_t i = 0; i < sizeof(dst); i++) {
                    dst[i] = 0xA5;
                }
                TEST_ASSERT_EQUAL_PTR(dst + doff, slm_memcpy(dst + doff, src + so, (size_t)n));
                if (n > 0) {
                    TEST_ASSERT_EQUAL_MEMORY(src + so, dst + doff, (size_t)n);
                }
                for (int i = 0; i < doff; i++) {
                    TEST_ASSERT_EQUAL_HEX8(0xA5, dst[i]);
                }
                TEST_ASSERT_EQUAL_HEX8(0xA5, dst[doff + n]);
            }
        }
    }
}

int test_suite_tcp_paws(void)
{
    UnityBegin("test_tcp_paws.c");
    RUN_TEST(test_fast_copy_exact);
    RUN_TEST(test_chksum_fast_matches_reference);
    RUN_TEST(test_newer_or_equal_tsval_passes);
    RUN_TEST(test_older_tsval_is_rejected);
    RUN_TEST(test_stale_ts_recent_is_ignored);
    RUN_TEST(test_gigabit_profile_settings);
    return UnityEnd();
}
