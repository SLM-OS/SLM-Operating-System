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

int test_suite_tcp_paws(void)
{
    UnityBegin("test_tcp_paws.c");
    RUN_TEST(test_newer_or_equal_tsval_passes);
    RUN_TEST(test_older_tsval_is_rejected);
    RUN_TEST(test_stale_ts_recent_is_ignored);
    RUN_TEST(test_gigabit_profile_settings);
    return UnityEnd();
}
