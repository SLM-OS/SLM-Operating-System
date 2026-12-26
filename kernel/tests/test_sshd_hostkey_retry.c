/*
 * test_sshd_hostkey_retry.c - sshd autostart tries a failed host-key read
 *                             again (#1719, item 1)
 *
 * Since #1609 a host key that is there but cannot be read is refused, not
 * replaced, and sshd stayed down after one such read at boot. Autostart now
 * tries up to 3 times, 200 ms apart, and only for that failure.
 *
 * The failure is a real one: the RAM disk under /mnt/files returns an error
 * for every read until the test ends the fault, so host_key.c, LittleFS and
 * sshd_start() run as they do on a board with a card that fails a read.
 * The test replaces the wait between two attempts (so the suite does not
 * sleep), counts the waits, and ends the fault during the Nth one.
 *
 * Every test starts and ends with sshd stopped, the stored key as it found
 * it and the real sleep in place.
 */

#if defined(NET_SSHD) && defined(ENABLE_NETWORKING)

#include "unity.h"
#include "test_harness.h"
#include "../include/blkdev.h"
#include "../include/littlefs_slm.h"
#include "../include/net.h"
#include "../include/rng.h"
#include "../include/string.h"
#include "../include/uart.h"
#include "../include/vfs.h"
#include "../net/ssh/host_key.h"
#include "../net/ssh/sshd.h"
#include "../net/ssh/sshd_autostart_test.h"
#include "lfs.h"

#include <stdbool.h>
#include <stdint.h>

#define KEY_FILE     "/etc/ssh/host_ed25519_key"
#define RETRY_PORT   2397u
#define NEVER        UINT32_MAX

/* ---- A RAM disk whose reads fail while `failing` is set ---- */

static struct {
    struct blkdev *dev;
    const struct blkdev_ops *real;
    struct blkdev_ops ops;
    bool     failing;
    uint32_t failed_reads;
    uint32_t waits;             /* waits between attempts */
    uint32_t wait_ms;           /* length asked for by the last one */
    uint32_t heal_at_wait;      /* the fault ends during this wait; NEVER */
    bool     net_started;       /* this suite brought the network up */
} rt;

static int rt_read(struct blkdev *dev, uint32_t block, uint32_t off,
                   void *buf, uint32_t size)
{
    if (rt.failing) {
        rt.failed_reads++;
        return BLKDEV_ERR_IO;
    }
    return rt.real->read(dev, block, off, buf, size);
}

/* In place of the 200 ms sleep between two attempts. */
static void rt_wait(uint32_t ms)
{
    rt.waits++;
    rt.wait_ms = ms;
    if (rt.waits == rt.heal_at_wait) {
        rt.failing = false;
    }
}

static struct lfs_mount *rt_begin(void)
{
    const char *sub;
    struct blkdev *dev = blkdev_find("ramdisk0");
    struct lfs_mount *files = vfs_get_mount_ctx("/mnt/files", &sub);
    if (!dev || !files) {
        unity_fail(__FILE__, __LINE__, "/mnt/files is not the RAM disk");
        return NULL;
    }
    /* sshd_start() needs the stack, as autostart brings it up first. */
    if (!net_is_up() && !rt.net_started) {
        if (net_init() != 0) {
            unity_fail(__FILE__, __LINE__, "net_init failed; sshd cannot listen");
            return NULL;
        }
        rt.net_started = true;
    }
    struct sshd_stats st;
    sshd_get_stats(&st);
    if (st.running) {
        unity_fail(__FILE__, __LINE__, "sshd is already running");
        return NULL;
    }
    sshd_invalidate_hostkey();      /* the next start reads the file */
    (void)rng_test_force_jitter_only(false);

    rt.dev = dev;
    rt.real = dev->ops;
    rt.ops = *dev->ops;
    rt.ops.read = rt_read;
    rt.failing = false;
    rt.failed_reads = 0;
    rt.waits = 0;
    rt.wait_ms = 0;
    rt.heal_at_wait = NEVER;
    dev->ops = &rt.ops;
    sshd_autostart_test_set_retry_sleep(rt_wait);
    return files;
}

/* Ends the fault and puts everything back; true if sshd was running. Call
 * before any assertion. */
static bool rt_end(void)
{
    rt.failing = false;
    sshd_autostart_test_set_retry_sleep(NULL);
    host_key_test_set_after_generate_hook(NULL);
    (void)rng_test_force_jitter_only(false);
    if (rt.dev) {
        rt.dev->ops = rt.real;
        rt.dev = NULL;
    }
    struct sshd_stats st;
    sshd_get_stats(&st);
    if (st.running) {
        (void)sshd_stop();
    }
    sshd_invalidate_hostkey();
    return st.running;
}

static int key_on_disk(struct lfs_mount *files, uint8_t *buf, size_t cap)
{
    int fd = littlefs_file_open(files, KEY_FILE, LFS_O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    int n = littlefs_file_read(files, fd, buf, cap);
    (void)littlefs_file_close(files, fd);
    return n;
}

/* A stored key that loads; its bytes in `key`. */
static bool stored_key(uint8_t key[HOST_KEY_RAW_BUF_LEN])
{
    if (host_key_load_or_generate(key) == HOST_KEY_OK) {
        return true;
    }
    /* A file an earlier test left damaged. */
    return host_key_regenerate(key) == HOST_KEY_OK;
}

struct outcome {
    int      rc;
    uint32_t attempts;
    uint32_t waits;
    uint32_t wait_ms;
    uint32_t failed_reads;
    bool     running;
    bool     key_kept;          /* the file holds the key it held before */
    bool     serves_stored;     /* sshd's public key is the stored one */
};

/* Every read of the card fails until the `heal_at_wait`th wait. */
static bool run_failing(uint32_t heal_at_wait, struct outcome *o)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN], now[HOST_KEY_RAW_BUF_LEN + 1];
    struct lfs_mount *files = rt_begin();
    if (!files) {
        return false;
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    rt.heal_at_wait = heal_at_wait;
    rt.failing = true;
    o->rc = sshd_autostart_test_start(RETRY_PORT, &o->attempts);
    rt.failing = false;
    o->waits = rt.waits;
    o->wait_ms = rt.wait_ms;
    o->failed_reads = rt.failed_reads;
    const uint8_t *pub = sshd_internal_public_key();
    o->serves_stored = pub != NULL &&
                       memcmp(pub, key + HOST_KEY_PRIV_LEN, HOST_KEY_PUB_LEN) == 0;
    const int n = key_on_disk(files, now, sizeof(now));
    o->key_kept = n == (int)HOST_KEY_RAW_BUF_LEN && memcmp(now, key, sizeof(key)) == 0;
    o->running = rt_end();
    if (!have_key) {
        unity_fail(__FILE__, __LINE__, "no stored host key to start from");
        return false;
    }
    return true;
}

/* One failed read: the second attempt starts sshd with the stored key. */
static void test_autostart_one_failed_key_read_still_starts(void)
{
    struct outcome o;
    if (!run_failing(1, &o)) {
        return;
    }
    TEST_ASSERT_TRUE_MESSAGE(o.failed_reads > 0, "no read of the card failed");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, o.rc);
    TEST_ASSERT_EQUAL_UINT32(2, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(1, o.waits);
    TEST_ASSERT_EQUAL_UINT32(200, o.wait_ms);
    TEST_ASSERT_TRUE_MESSAGE(o.running, "sshd is not running after the retry");
    TEST_ASSERT_TRUE_MESSAGE(o.serves_stored, "sshd does not use the stored key");
    TEST_ASSERT_TRUE_MESSAGE(o.key_kept, "the key file changed");
}

/* Two failed reads: the third attempt starts sshd. */
static void test_autostart_two_failed_key_reads_still_start(void)
{
    struct outcome o;
    if (!run_failing(2, &o)) {
        return;
    }
    TEST_ASSERT_TRUE_MESSAGE(o.failed_reads > 0, "no read of the card failed");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, o.rc);
    TEST_ASSERT_EQUAL_UINT32(3, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(2, o.waits);
    TEST_ASSERT_EQUAL_UINT32(200, o.wait_ms);
    TEST_ASSERT_TRUE_MESSAGE(o.running, "sshd is not running after two retries");
    TEST_ASSERT_TRUE_MESSAGE(o.serves_stored, "sshd does not use the stored key");
    TEST_ASSERT_TRUE_MESSAGE(o.key_kept, "the key file changed");
}

/* Three failed reads: sshd stays down, after exactly 3 attempts and 2 waits,
 * and the key file is not replaced. */
static void test_autostart_three_failed_key_reads_refuse(void)
{
    struct outcome o;
    if (!run_failing(NEVER, &o)) {
        return;
    }
    TEST_ASSERT_TRUE_MESSAGE(o.failed_reads > 0, "no read of the card failed");
    TEST_ASSERT_EQUAL_INT(SSHD_E_HOSTKEY_READ, o.rc);
    TEST_ASSERT_EQUAL_UINT32(3, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(2, o.waits);
    TEST_ASSERT_EQUAL_UINT32(200, o.wait_ms);
    TEST_ASSERT_FALSE_MESSAGE(o.running, "sshd started without its host key");
    TEST_ASSERT_TRUE_MESSAGE(o.key_kept, "the key file changed");
}

/* No key file: one attempt makes a key and starts sshd. Nothing is retried. */
static void test_autostart_missing_key_is_generated_not_retried(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN], now[HOST_KEY_RAW_BUF_LEN + 1];
    uint32_t attempts = 0;
    struct lfs_mount *files = rt_begin();
    if (!files) {
        return;
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    const int removed = littlefs_remove(files, KEY_FILE);
    const bool seeded = rng_boot_entropy_ok();

    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    const uint32_t waits = rt.waits;
    const int n = key_on_disk(files, now, sizeof(now));
    const bool running = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, removed);
    TEST_ASSERT_TRUE_MESSAGE(seeded, "boot is not seeded; no key can be made");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_TRUE(running);
    TEST_ASSERT_EQUAL_INT((int)HOST_KEY_RAW_BUF_LEN, n);
    TEST_ASSERT_TRUE_MESSAGE(memcmp(now, key, sizeof(key)) != 0,
                             "the removed key is back; no new key was made");
}

/* A key file of the wrong size is refused on the first attempt, and left as
 * it is. */
static void test_autostart_damaged_key_is_not_retried(void)
{
    static const char junk[] = "0123456789";
    uint8_t key[HOST_KEY_RAW_BUF_LEN], now[HOST_KEY_RAW_BUF_LEN + 1];
    uint32_t attempts = 0;
    struct lfs_mount *files = rt_begin();
    if (!files) {
        return;
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    const int put = littlefs_put_file(files, KEY_FILE, junk, sizeof(junk) - 1);

    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    const uint32_t waits = rt.waits;
    const int n = key_on_disk(files, now, sizeof(now));
    const bool same = n == (int)sizeof(junk) - 1 && memcmp(now, junk, sizeof(junk) - 1) == 0;
    const bool running = rt_end();
    /* A valid key again for the suites after this one. */
    const int restored = host_key_regenerate(key);

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(SSHD_E_NO_HOSTKEY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(running, "sshd started with a damaged host key");
    TEST_ASSERT_TRUE_MESSAGE(same, "the damaged key file was changed");
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, restored);
}

/* host_key.c tells the two apart: a wrong size is HOST_KEY_E_DAMAGED, a
 * failed read HOST_KEY_E_LOAD (the retry rests on this). */
static void test_host_key_damaged_and_unreadable_have_own_codes(void)
{
    static const char junk[] = "0123456789";
    uint8_t key[HOST_KEY_RAW_BUF_LEN], got[HOST_KEY_RAW_BUF_LEN];
    struct lfs_mount *files = rt_begin();
    if (!files) {
        return;
    }
    const bool have_key = stored_key(key);
    rt.failing = true;
    const int unreadable = host_key_load_or_generate(got);
    rt.failing = false;
    const uint32_t failed_reads = rt.failed_reads;
    const int put = littlefs_put_file(files, KEY_FILE, junk, sizeof(junk) - 1);
    const int damaged = host_key_load_or_generate(got);
    (void)rt_end();
    const int restored = host_key_regenerate(key);

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_TRUE_MESSAGE(failed_reads > 0, "no read of the card failed");
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_LOAD, unreadable);
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_DAMAGED, damaged);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, restored);
}

/* The weak-entropy refusal (#1648) is never retried: on a jitter-only boot
 * sshd_start refuses at its first line, once. The card's reads fail too
 * here, so a retry loop that looked at the key before the entropy would
 * show up as waits. */
static void test_autostart_jitter_only_refusal_is_not_retried(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
    uint32_t attempts = 0;
    struct lfs_mount *files = rt_begin();
    if (!files) {
        return;
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    (void)rng_test_force_jitter_only(true);
    rt.failing = true;
    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    rt.failing = false;
    const uint32_t waits = rt.waits;
    const bool running = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_E_ENTROPY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(running, "sshd started on a jitter-only boot");
}

static void demote_after_generate(void)
{
    (void)rng_test_force_jitter_only(true);
}

/* The same refusal from inside the key load: no key file, and the boot's
 * entropy class drops while the new key is made (HOST_KEY_E_ENTROPY). One
 * attempt, no wait, no key written. */
static void test_autostart_entropy_refusal_from_key_load_is_not_retried(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN], now[HOST_KEY_RAW_BUF_LEN + 1];
    uint32_t attempts = 0;
    struct lfs_mount *files = rt_begin();
    if (!files) {
        return;
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    const int removed = littlefs_remove(files, KEY_FILE);
    const bool seeded = rng_boot_entropy_ok();
    host_key_test_set_after_generate_hook(demote_after_generate);

    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    const uint32_t waits = rt.waits;
    const int n = key_on_disk(files, now, sizeof(now));
    const bool running = rt_end();
    const int restored = host_key_regenerate(key);

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, removed);
    TEST_ASSERT_TRUE_MESSAGE(seeded, "boot is not seeded; the first gate refuses");
    TEST_ASSERT_EQUAL_INT(SSHD_E_ENTROPY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(running, "sshd started after the entropy refusal");
    TEST_ASSERT_TRUE_MESSAGE(n == -1, "a key was written");
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, restored);
}

int test_suite_sshd_hostkey_retry(void)
{
    UnityBegin("sshd autostart: host-key read retry (#1719)");

    RUN_TEST(test_host_key_damaged_and_unreadable_have_own_codes);
    RUN_TEST(test_autostart_one_failed_key_read_still_starts);
    RUN_TEST(test_autostart_two_failed_key_reads_still_start);
    RUN_TEST(test_autostart_three_failed_key_reads_refuse);
    RUN_TEST(test_autostart_missing_key_is_generated_not_retried);
    RUN_TEST(test_autostart_damaged_key_is_not_retried);
    RUN_TEST(test_autostart_jitter_only_refusal_is_not_retried);
    RUN_TEST(test_autostart_entropy_refusal_from_key_load_is_not_retried);

    /* Leave the network as the suite found it. */
    if (rt.net_started) {
        (void)net_shutdown();
        rt.net_started = false;
    }
    return UnityEnd();
}

#else
typedef int test_sshd_hostkey_retry_unused_t;
#endif
