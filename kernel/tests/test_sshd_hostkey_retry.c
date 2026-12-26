/*
 * test_sshd_hostkey_retry.c - sshd autostart tries a failed host-key read
 *                             again (#1719, item 1)
 *
 * Since #1609 a host key that is there but cannot be read is refused, not
 * replaced, and sshd stayed down after one such read at boot. Autostart now
 * tries up to 3 times, 200 ms apart, and only for that failure.
 *
 * Two kinds of fault are used:
 *   - the block device under /mnt/files returns an error for every read
 *     until the test ends the fault, so host_key.c, LittleFS and sshd_start()
 *     run as they do on a board with a card that fails a read;
 *   - host_key.c's read-result hook changes the result of the one read of
 *     the key's bytes (an error, or fewer bytes than the file has), for the
 *     cases a whole-device fault cannot make and for the test that runs
 *     sshd_autostart() itself, whose config read must still work.
 * The tests replace the wait between two attempts (so the suite does not
 * sleep), count the waits, and end a device fault during the Nth one.
 *
 * Every test starts and ends with sshd stopped, the real sleep in place and
 * the key file, its .pub file and sshd.conf holding the bytes they held
 * before it (or absent, if they were).
 *
 * The suite needs /mnt/files, a network stack that comes up and a stopped
 * sshd. Where one of them is missing (a board without a NIC or without
 * carrier, an sshd someone started with `sshd start` before `ktest`; a
 * test kernel runs no autostart) its tests are skipped by name, and it only
 * shuts the stack down if it brought it up. Directories it had to make
 * (/etc, /etc/ssh) stay. The copies it keeps of the key are wiped when
 * each test ends.
 */

#if defined(NET_SSHD) && defined(ENABLE_NETWORKING)

#include "unity.h"
#include "test_harness.h"
#include "../include/blkdev.h"
#include "../include/littlefs_slm.h"
#include "../include/net.h"
#include "../include/net_driver.h"
#include "../include/rng.h"
#include "../include/shell.h"
#include "../include/string.h"
#include "../include/uart.h"
#include "../include/vfs.h"
#include "../net/ssh/host_key.h"
#include "../net/ssh/sshd.h"
#include "../net/ssh/sshd_autostart.h"
#include "../net/ssh/sshd_autostart_test.h"
#include "lfs.h"

#include <stdbool.h>
#include <stdint.h>

#define KEY_FILE     "/etc/ssh/host_ed25519_key"
#define PUB_FILE     "/etc/ssh/host_ed25519_key.pub"
#define CONF_FILE    "/etc/sshd.conf"
#define RETRY_PORT   2397u
#define NEVER        UINT32_MAX

/* A file as the test found it: `len` bytes, or absent. */
struct kept_file {
    const char *path;
    int         len;            /* -1: no such file */
    uint8_t     data[512];
};

static struct {
    struct lfs_mount *files;
    struct blkdev *dev;
    const struct blkdev_ops *real;
    struct blkdev_ops ops;
    bool     failing;           /* every read of the device fails */
    uint32_t failed_reads;
    uint32_t waits;             /* waits between attempts */
    uint32_t wait_ms;           /* length asked for by the last one */
    uint32_t heal_at_wait;      /* the device fault ends during this wait; NEVER */
    uint32_t waits_lock_free;   /* waits during which the shell lock was free */
    uint32_t attempts_seen;     /* attempt hook calls */
    uint32_t attempts_locked;   /* of those, with the shell lock held */
    uint32_t key_reads;         /* read-result hook calls */
    uint32_t bad_key_reads;     /* the first N of them are changed ... */
    int      bad_key_result;    /* ... to this, or to one byte short if 0 */
    bool     net_started;       /* this suite brought the network up */
    const char *skip;           /* why the test cannot run here */
    struct kept_file key, pub, conf;
} rt = {
    .key  = { .path = KEY_FILE },
    .pub  = { .path = PUB_FILE },
    .conf = { .path = CONF_FILE },
};

static int rt_read(struct blkdev *dev, uint32_t block, uint32_t off,
                   void *buf, uint32_t size)
{
    if (rt.failing) {
        rt.failed_reads++;
        return BLKDEV_ERR_IO;
    }
    return rt.real->read(dev, block, off, buf, size);
}

/* True when the running task holds the shell mutation lock. */
static bool holds_shell_lock(void)
{
    const bool took = shell_mutation_lock();
    shell_mutation_unlock(took);
    return !took;
}

/* In place of the 200 ms sleep between two attempts. */
static void rt_wait(uint32_t ms)
{
    rt.waits++;
    rt.wait_ms = ms;
    if (!holds_shell_lock()) {
        rt.waits_lock_free++;
    }
    if (rt.waits == rt.heal_at_wait) {
        rt.failing = false;
    }
}

/* At the start of every attempt, before sshd_start(). */
static void rt_attempt(void)
{
    rt.attempts_seen++;
    if (holds_shell_lock()) {
        rt.attempts_locked++;
    }
}

/* The result of the read of the key's bytes. */
static int rt_key_read(int n)
{
    rt.key_reads++;
    if (rt.key_reads > rt.bad_key_reads) {
        return n;
    }
    if (rt.bad_key_result != 0) {
        return rt.bad_key_result;
    }
    return (n > 0) ? n - 1 : n;
}

/* 0, or -1 when the file could not be kept (too large, or unreadable). */
static int keep_file(struct lfs_mount *files, struct kept_file *f)
{
    f->len = -1;
    int fd = littlefs_file_open(files, f->path, LFS_O_RDONLY);
    if (fd == LFS_ERR_NOENT) {
        return 0;
    }
    if (fd < 0) {
        return -1;
    }
    const int size = littlefs_file_size(files, fd);
    int n = -1;
    if (size >= 0 && (size_t)size <= sizeof(f->data)) {
        n = littlefs_file_read(files, fd, f->data, sizeof(f->data));
    }
    (void)littlefs_file_close(files, fd);
    if (n != size) {
        return -1;
    }
    f->len = n;
    return 0;
}

static bool put_back(struct lfs_mount *files, const struct kept_file *f)
{
    if (f->len < 0) {
        const int rc = littlefs_remove(files, f->path);
        return rc == 0 || rc == LFS_ERR_NOENT;
    }
    return littlefs_put_file(files, f->path, f->data, (size_t)f->len) == 0;
}

/* The mount, or NULL: then the test failed, or rt.skip says why it cannot
 * run here. Nothing is changed before every check has passed. */
static struct lfs_mount *rt_begin(void)
{
    const char *sub;
    rt.skip = NULL;
    struct lfs_mount *files = vfs_get_mount_ctx("/mnt/files", &sub);
    if (!files) {
        rt.skip = "no /mnt/files mount";
        return NULL;
    }
    struct blkdev *dev = littlefs_mount_device(files);
    if (!dev || !dev->ops || !dev->ops->read) {
        unity_fail(__FILE__, __LINE__, "/mnt/files has no block device to fault");
        return NULL;
    }
    struct sshd_stats st;
    sshd_get_stats(&st);
    if (st.running) {
        rt.skip = "sshd is running; the suite needs it stopped (`sshd stop` first)";
        return NULL;
    }
    /* sshd_start() needs the stack, as autostart brings it up first. */
    if (!net_is_up()) {
        const int rc = net_init();
        if (rc != 0) {
            /* As test_net_init_live (#1347): a skip only without a NIC
             * driver or without carrier. */
            if (net_get_driver() == NULL && net_get_driver_class(NET_IF_ETH) == NULL &&
                net_get_driver_class(NET_IF_USB) == NULL) {
                rt.skip = "no NIC driver on this platform";
            } else if (rc == NET_E_LINK_DOWN) {
                rt.skip = "NIC present, no link at init: no carrier (cable or switch port)";
            } else {
                unity_fail(__FILE__, __LINE__, "net_init failed with a NIC driver registered");
            }
            return NULL;
        }
        rt.net_started = true;
    }
    if (keep_file(files, &rt.key) != 0 || keep_file(files, &rt.pub) != 0 ||
        keep_file(files, &rt.conf) != 0) {
        unity_fail(__FILE__, __LINE__, "could not keep the key, .pub or sshd.conf file");
        return NULL;
    }
    sshd_invalidate_hostkey();      /* the next start reads the file */
    (void)rng_test_force_jitter_only(false);

    rt.files = files;
    rt.dev = dev;
    rt.real = dev->ops;
    rt.ops = *dev->ops;
    rt.ops.read = rt_read;
    rt.failing = false;
    rt.failed_reads = 0;
    rt.waits = 0;
    rt.wait_ms = 0;
    rt.heal_at_wait = NEVER;
    rt.waits_lock_free = 0;
    rt.attempts_seen = 0;
    rt.attempts_locked = 0;
    rt.key_reads = 0;
    rt.bad_key_reads = 0;
    rt.bad_key_result = 0;
    dev->ops = &rt.ops;
    sshd_autostart_test_set_retry_sleep(rt_wait);
    sshd_autostart_test_set_attempt_hook(rt_attempt);
    host_key_test_set_read_result_hook(rt_key_read);
    return files;
}

/* For a test whose rt_begin() returned NULL. */
#define RT_SKIP_OR_FAILED()                                         \
    do {                                                            \
        if (rt.skip != NULL) {                                      \
            TEST_IGNORE_MESSAGE(rt.skip);                           \
        }                                                           \
        return;                                                     \
    } while (0)

struct rt_ended {
    bool running;               /* sshd was running */
    bool restored;              /* the three files are as they were */
};

/* Ends the faults and puts everything back. Call before any assertion. */
static struct rt_ended rt_end(void)
{
    struct rt_ended e = { false, true };
    rt.failing = false;
    sshd_autostart_test_set_retry_sleep(NULL);
    sshd_autostart_test_set_attempt_hook(NULL);
    host_key_test_set_read_result_hook(NULL);
    host_key_test_set_after_generate_hook(NULL);
    (void)rng_test_force_jitter_only(false);
    if (rt.dev) {
        rt.dev->ops = rt.real;
        rt.dev = NULL;
    }
    struct sshd_stats st;
    sshd_get_stats(&st);
    e.running = st.running;
    if (st.running) {
        (void)sshd_stop();
    }
    if (rt.files) {
        const bool key = put_back(rt.files, &rt.key);
        const bool pub = put_back(rt.files, &rt.pub);
        const bool conf = put_back(rt.files, &rt.conf);
        e.restored = key && pub && conf;
        rt.files = NULL;
    }
    /* A board's real private key was in here. */
    memset(rt.key.data, 0, sizeof(rt.key.data));
    rt.key.len = -1;
    sshd_invalidate_hostkey();
    return e;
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

/* A stored key that loads; its bytes in `key`. (rt_end puts back whatever
 * the file held before, a damaged file included.) */
static bool stored_key(uint8_t key[HOST_KEY_RAW_BUF_LEN])
{
    if (host_key_load_or_generate(key) == HOST_KEY_OK) {
        return true;
    }
    return host_key_regenerate(key) == HOST_KEY_OK;
}

static bool serves(const uint8_t key[HOST_KEY_RAW_BUF_LEN])
{
    const uint8_t *pub = sshd_internal_public_key();
    return pub != NULL && memcmp(pub, key + HOST_KEY_PRIV_LEN, HOST_KEY_PUB_LEN) == 0;
}

static bool key_file_is(struct lfs_mount *files, const uint8_t key[HOST_KEY_RAW_BUF_LEN])
{
    uint8_t now[HOST_KEY_RAW_BUF_LEN + 1];
    const int n = key_on_disk(files, now, sizeof(now));
    return n == (int)HOST_KEY_RAW_BUF_LEN && memcmp(now, key, HOST_KEY_RAW_BUF_LEN) == 0;
}

struct outcome {
    int      rc;
    uint32_t attempts;
    uint32_t waits;
    uint32_t wait_ms;
    uint32_t failed_reads;
    bool     running;
    bool     restored;
    bool     key_kept;          /* the file holds the key it held before */
    bool     serves_stored;     /* sshd's public key is the stored one */
};

/* Every read of the device fails until the `heal_at_wait`th wait. */
static bool run_failing(uint32_t heal_at_wait, struct outcome *o)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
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
    o->serves_stored = serves(key);
    o->key_kept = key_file_is(files, key);
    const struct rt_ended e = rt_end();
    o->running = e.running;
    o->restored = e.restored;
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
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE_MESSAGE(o.failed_reads > 0, "no read of the device failed");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, o.rc);
    TEST_ASSERT_EQUAL_UINT32(2, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(1, o.waits);
    TEST_ASSERT_EQUAL_UINT32(200, o.wait_ms);
    TEST_ASSERT_TRUE_MESSAGE(o.running, "sshd is not running after the retry");
    TEST_ASSERT_TRUE_MESSAGE(o.serves_stored, "sshd does not use the stored key");
    TEST_ASSERT_TRUE_MESSAGE(o.key_kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(o.restored, "the files were not put back");
}

/* Two failed reads: the third attempt starts sshd. */
static void test_autostart_two_failed_key_reads_still_start(void)
{
    struct outcome o;
    if (!run_failing(2, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE_MESSAGE(o.failed_reads > 0, "no read of the device failed");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, o.rc);
    TEST_ASSERT_EQUAL_UINT32(3, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(2, o.waits);
    TEST_ASSERT_EQUAL_UINT32(200, o.wait_ms);
    TEST_ASSERT_TRUE_MESSAGE(o.running, "sshd is not running after two retries");
    TEST_ASSERT_TRUE_MESSAGE(o.serves_stored, "sshd does not use the stored key");
    TEST_ASSERT_TRUE_MESSAGE(o.key_kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(o.restored, "the files were not put back");
}

/* Three failed reads: sshd stays down, after exactly 3 attempts and 2 waits,
 * and the key file is not replaced. */
static void test_autostart_three_failed_key_reads_refuse(void)
{
    struct outcome o;
    if (!run_failing(NEVER, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE_MESSAGE(o.failed_reads > 0, "no read of the device failed");
    TEST_ASSERT_EQUAL_INT(SSHD_E_HOSTKEY_READ, o.rc);
    TEST_ASSERT_EQUAL_UINT32(3, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(2, o.waits);
    TEST_ASSERT_EQUAL_UINT32(200, o.wait_ms);
    TEST_ASSERT_FALSE_MESSAGE(o.running, "sshd started without its host key");
    TEST_ASSERT_TRUE_MESSAGE(o.key_kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(o.restored, "the files were not put back");
}

/* No key file: one attempt makes a key and starts sshd. Nothing is retried. */
static void test_autostart_missing_key_is_generated_not_retried(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN], now[HOST_KEY_RAW_BUF_LEN + 1];
    uint32_t attempts = 0;
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    const int removed = littlefs_remove(files, KEY_FILE);
    const bool seeded = rng_boot_entropy_ok();

    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    const uint32_t waits = rt.waits;
    const int n = key_on_disk(files, now, sizeof(now));
    const struct rt_ended e = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, removed);
    TEST_ASSERT_TRUE_MESSAGE(seeded, "boot is not seeded; no key can be made");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_TRUE(e.running);
    TEST_ASSERT_EQUAL_INT((int)HOST_KEY_RAW_BUF_LEN, n);
    TEST_ASSERT_TRUE_MESSAGE(memcmp(now, key, sizeof(key)) != 0,
                             "the removed key is back; no new key was made");
    TEST_ASSERT_TRUE_MESSAGE(e.restored, "the files were not put back");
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
        RT_SKIP_OR_FAILED();
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    const int put = littlefs_put_file(files, KEY_FILE, junk, sizeof(junk) - 1);

    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    const uint32_t waits = rt.waits;
    const int n = key_on_disk(files, now, sizeof(now));
    const bool same = n == (int)sizeof(junk) - 1 && memcmp(now, junk, sizeof(junk) - 1) == 0;
    const struct rt_ended e = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(SSHD_E_NO_HOSTKEY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(e.running, "sshd started with a damaged host key");
    TEST_ASSERT_TRUE_MESSAGE(same, "the damaged key file was changed");
    TEST_ASSERT_TRUE_MESSAGE(e.restored, "the files were not put back");
}

/* host_key.c tells the two apart: a wrong size is HOST_KEY_E_DAMAGED, a
 * failed read HOST_KEY_E_LOAD (the retry rests on this). */
static void test_host_key_damaged_and_unreadable_have_own_codes(void)
{
    static const char junk[] = "0123456789";
    uint8_t key[HOST_KEY_RAW_BUF_LEN], got[HOST_KEY_RAW_BUF_LEN];
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    const bool have_key = stored_key(key);
    rt.failing = true;
    const int unreadable = host_key_load_or_generate(got);
    rt.failing = false;
    const uint32_t failed_reads = rt.failed_reads;
    const int put = littlefs_put_file(files, KEY_FILE, junk, sizeof(junk) - 1);
    const int damaged = host_key_load_or_generate(got);
    const struct rt_ended e = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_TRUE_MESSAGE(failed_reads > 0, "no read of the device failed");
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_LOAD, unreadable);
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_DAMAGED, damaged);
    TEST_ASSERT_TRUE_MESSAGE(e.restored, "the files were not put back");
}

/* A key file of the right size whose read comes back one byte short is a
 * failed read (HOST_KEY_E_LOAD), not a damaged key: the next read may give
 * all of it. The file's size was right, so nothing says it is damaged. */
static void test_host_key_short_read_is_a_read_failure(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN], got[HOST_KEY_RAW_BUF_LEN];
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    const bool have_key = stored_key(key);
    rt.key_reads = 0;
    rt.bad_key_reads = 1;
    rt.bad_key_result = 0;          /* one byte short */
    const int rc = host_key_load_or_generate(got);
    const uint32_t reads = rt.key_reads;
    bool wiped = true;
    for (size_t i = 0; i < sizeof(got); i++) {
        wiped = wiped && got[i] == 0;
    }
    const bool kept = key_file_is(files, key);
    const struct rt_ended e = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_UINT32(1, reads);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_LOAD, rc);
    TEST_ASSERT_TRUE_MESSAGE(wiped, "part of the key was left in the caller's buffer");
    TEST_ASSERT_TRUE_MESSAGE(kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(e.restored, "the files were not put back");
}

/* ... and autostart tries it again: the second read is whole, sshd starts
 * with the stored key. */
static void test_autostart_short_key_read_is_retried(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
    uint32_t attempts = 0;
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    rt.key_reads = 0;
    rt.bad_key_reads = 1;
    rt.bad_key_result = 0;          /* one byte short */
    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    const uint32_t waits = rt.waits;
    const uint32_t reads = rt.key_reads;
    const bool serves_stored = serves(key);
    const bool kept = key_file_is(files, key);
    const struct rt_ended e = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(2, attempts);
    TEST_ASSERT_EQUAL_UINT32(1, waits);
    TEST_ASSERT_EQUAL_UINT32(2, reads);
    TEST_ASSERT_TRUE_MESSAGE(e.running, "sshd is not running after the retry");
    TEST_ASSERT_TRUE_MESSAGE(serves_stored, "sshd does not use the stored key");
    TEST_ASSERT_TRUE_MESSAGE(kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(e.restored, "the files were not put back");
}

/* A key file of the wrong size is damaged whatever a read of it would do:
 * the size alone decides, the bytes are not read (the hook would turn that
 * read into an I/O error, and a failed read is retried). */
static void test_host_key_wrong_size_is_damaged_without_a_read(void)
{
    static const char junk[] = "0123456789";
    uint8_t key[HOST_KEY_RAW_BUF_LEN], got[HOST_KEY_RAW_BUF_LEN];
    uint32_t attempts = 0;
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    const int put = littlefs_put_file(files, KEY_FILE, junk, sizeof(junk) - 1);
    rt.key_reads = 0;
    rt.bad_key_reads = NEVER;       /* every read of the bytes fails */
    rt.bad_key_result = LFS_ERR_IO;
    const int load = host_key_load_or_generate(got);
    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    const uint32_t waits = rt.waits;
    const uint32_t reads = rt.key_reads;
    const struct rt_ended e = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_DAMAGED, load);
    TEST_ASSERT_EQUAL_INT(SSHD_E_NO_HOSTKEY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_EQUAL_UINT32(0, reads);
    TEST_ASSERT_FALSE_MESSAGE(e.running, "sshd started with a damaged host key");
    TEST_ASSERT_TRUE_MESSAGE(e.restored, "the files were not put back");
}

/* The weak-entropy refusal (#1648) is never retried: on a jitter-only boot
 * sshd_start refuses at its first line, once. The device's reads fail too
 * here, so a retry loop that looked at the key before the entropy would
 * show up as waits. */
static void test_autostart_jitter_only_refusal_is_not_retried(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
    uint32_t attempts = 0;
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    (void)rng_test_force_jitter_only(true);
    rt.failing = true;
    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    rt.failing = false;
    const uint32_t waits = rt.waits;
    const struct rt_ended e = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_E_ENTROPY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(e.running, "sshd started on a jitter-only boot");
    TEST_ASSERT_TRUE_MESSAGE(e.restored, "the files were not put back");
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
        RT_SKIP_OR_FAILED();
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    const int removed = littlefs_remove(files, KEY_FILE);
    const bool seeded = rng_boot_entropy_ok();
    host_key_test_set_after_generate_hook(demote_after_generate);

    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    const uint32_t waits = rt.waits;
    const int n = key_on_disk(files, now, sizeof(now));
    const struct rt_ended e = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, removed);
    TEST_ASSERT_TRUE_MESSAGE(seeded, "boot is not seeded; the first gate refuses");
    TEST_ASSERT_EQUAL_INT(SSHD_E_ENTROPY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(e.running, "sshd started after the entropy refusal");
    TEST_ASSERT_TRUE_MESSAGE(n == -1, "a key was written");
    TEST_ASSERT_TRUE_MESSAGE(e.restored, "the files were not put back");
}

/* Each attempt runs under the shell mutation lock, as `sshd start`, `sshd
 * stop` and `sshd regenerate-host-key` do from a telnet session, so an
 * attempt and such a command never overlap; and the lock is free during
 * each wait, so those commands are not held up by it. Three failed reads:
 * three attempts, two waits. */
static void test_autostart_attempt_holds_shell_lock_wait_does_not(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
    uint32_t attempts = 0;
    if (holds_shell_lock()) {
        TEST_IGNORE_MESSAGE("the caller holds the shell lock (run under ktest); "
                            "the boot run checks this");
    }
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    rt.failing = true;
    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    rt.failing = false;
    const uint32_t seen = rt.attempts_seen, locked = rt.attempts_locked;
    const uint32_t waits = rt.waits, waits_free = rt.waits_lock_free;
    const bool left_locked = holds_shell_lock();
    const struct rt_ended e = rt_end();

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_E_HOSTKEY_READ, rc);
    TEST_ASSERT_EQUAL_UINT32(3, attempts);
    TEST_ASSERT_EQUAL_UINT32(3, seen);
    TEST_ASSERT_EQUAL_UINT32(3, locked);
    TEST_ASSERT_EQUAL_UINT32(2, waits);
    TEST_ASSERT_EQUAL_UINT32(2, waits_free);
    TEST_ASSERT_FALSE_MESSAGE(left_locked, "the shell lock is still held afterwards");
    TEST_ASSERT_TRUE_MESSAGE(e.restored, "the files were not put back");
}

/* sshd_autostart() itself, the function the boot calls: enabled by
 * sshd.conf on a seeded boot, with the first `bad_reads` reads of the key's
 * bytes failing. (The device stays healthy, so the config is read.) */
struct real_outcome {
    bool     have_key, conf_written;
    bool     listening;
    uint16_t port;
    uint32_t attempts_seen, waits, wait_ms, key_reads;
    bool     serves_stored, key_kept, restored;
};

static bool run_real_autostart(uint32_t bad_reads, struct real_outcome *o)
{
    static const char conf[] = "enabled=true\nport=2397\n";
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
    struct lfs_mount *files = rt_begin();
    if (!files) {
        return false;
    }
    o->have_key = stored_key(key);
    sshd_invalidate_hostkey();
    (void)littlefs_mkdir(files, "/etc");
    o->conf_written = littlefs_put_file(files, CONF_FILE, conf, sizeof(conf) - 1) == 0;
    rt.key_reads = 0;
    rt.bad_key_reads = bad_reads;
    rt.bad_key_result = LFS_ERR_IO;

    sshd_autostart();

    o->listening = sshd_listening();
    o->port = sshd_listen_port();
    o->attempts_seen = rt.attempts_seen;
    o->waits = rt.waits;
    o->wait_ms = rt.wait_ms;
    o->key_reads = rt.key_reads;
    o->serves_stored = serves(key);
    o->key_kept = key_file_is(files, key);
    o->restored = rt_end().restored;
    return true;
}

/* Two failed reads of the key at boot: autostart waits twice, 200 ms each,
 * and sshd listens on the configured port with the stored key. */
static void test_autostart_entry_retries_key_read_then_listens(void)
{
    struct real_outcome o;
    if (!run_real_autostart(2, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE(o.have_key);
    TEST_ASSERT_TRUE(o.conf_written);
    TEST_ASSERT_TRUE_MESSAGE(o.listening, "sshd is not listening after autostart");
    TEST_ASSERT_EQUAL_UINT32(RETRY_PORT, o.port);
    TEST_ASSERT_EQUAL_UINT32(3, o.attempts_seen);
    TEST_ASSERT_EQUAL_UINT32(2, o.waits);
    TEST_ASSERT_EQUAL_UINT32(200, o.wait_ms);
    TEST_ASSERT_EQUAL_UINT32(3, o.key_reads);
    TEST_ASSERT_TRUE_MESSAGE(o.serves_stored, "sshd does not use the stored key");
    TEST_ASSERT_TRUE_MESSAGE(o.key_kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(o.restored, "the files were not put back");
}

/* A key that reads at once: one attempt, no wait, the stored key. The plain
 * boot of a board that has its key. */
static void test_autostart_entry_reads_stored_key_without_waiting(void)
{
    struct real_outcome o;
    if (!run_real_autostart(0, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE(o.have_key);
    TEST_ASSERT_TRUE(o.conf_written);
    TEST_ASSERT_TRUE_MESSAGE(o.listening, "sshd is not listening after autostart");
    TEST_ASSERT_EQUAL_UINT32(RETRY_PORT, o.port);
    TEST_ASSERT_EQUAL_UINT32(1, o.attempts_seen);
    TEST_ASSERT_EQUAL_UINT32(0, o.waits);
    TEST_ASSERT_EQUAL_UINT32(1, o.key_reads);
    TEST_ASSERT_TRUE_MESSAGE(o.serves_stored, "sshd does not use the stored key");
    TEST_ASSERT_TRUE_MESSAGE(o.key_kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(o.restored, "the files were not put back");
}

/* The fixture itself: a test that replaces the key and its .pub file, and
 * one that damages the key, leave both files with the bytes they had. */
static void test_retry_fixture_puts_key_and_pub_back(void)
{
    static struct kept_file found_key = { .path = KEY_FILE }, found_pub = { .path = PUB_FILE };
    static struct kept_file key0 = { .path = KEY_FILE }, pub0 = { .path = PUB_FILE };
    static struct kept_file key1 = { .path = KEY_FILE }, pub1 = { .path = PUB_FILE };
    static const char junk[] = "0123456789";
    uint8_t made[HOST_KEY_RAW_BUF_LEN];
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    (void)rt_end();                 /* the suite can run here; nothing changed */

    /* A key and a .pub for the fixture to keep, whatever the mount holds
     * (nothing, on a fresh RAM disk); what it holds is put back at the end. */
    const int found = keep_file(files, &found_key) + keep_file(files, &found_pub);
    const bool have_key = found == 0 && stored_key(made);
    const int kept0 = keep_file(files, &key0) + keep_file(files, &pub0);

    int regen = -1, put = -1, unpub = -1, kept1 = -1;
    struct rt_ended e = { false, false };
    const bool began = have_key && rt_begin() != NULL;
    if (began) {
        regen = host_key_regenerate(made);
        put = littlefs_put_file(files, KEY_FILE, junk, sizeof(junk) - 1);
        unpub = littlefs_remove(files, PUB_FILE);
        e = rt_end();
        kept1 = keep_file(files, &key1) + keep_file(files, &pub1);
    }
    bool as_found = true;
    if (found == 0) {
        const bool k = put_back(files, &found_key);
        const bool p = put_back(files, &found_pub);
        as_found = k && p;
    }
    sshd_invalidate_hostkey();
    const int key0_len = key0.len, pub0_len = pub0.len;
    const bool key_back = key0_len > 0 && key1.len == key0_len &&
                          memcmp(key1.data, key0.data, (size_t)key0_len) == 0;
    const bool pub_back = pub0_len > 0 && pub1.len == pub0_len &&
                          memcmp(pub1.data, pub0.data, (size_t)pub0_len) == 0;
    /* A board's real private key was in these. */
    memset(found_key.data, 0, sizeof(found_key.data));
    memset(key0.data, 0, sizeof(key0.data));
    memset(key1.data, 0, sizeof(key1.data));
    memset(made, 0, sizeof(made));

    TEST_ASSERT_EQUAL_INT(0, found);
    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_TRUE(began);
    TEST_ASSERT_TRUE(as_found);
    TEST_ASSERT_EQUAL_INT(0, kept0);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, regen);
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(0, unpub);
    TEST_ASSERT_TRUE(e.restored);
    TEST_ASSERT_EQUAL_INT(0, kept1);
    TEST_ASSERT_EQUAL_INT((int)HOST_KEY_RAW_BUF_LEN, key0_len);
    TEST_ASSERT_TRUE_MESSAGE(key_back, "the key file was not put back");
    TEST_ASSERT_TRUE_MESSAGE(pub0_len > 0, "there was no .pub file to start from");
    TEST_ASSERT_TRUE_MESSAGE(pub_back, "the .pub file was not put back");
}

int test_suite_sshd_hostkey_retry(void)
{
    UnityBegin("sshd autostart: host-key read retry (#1719)");

    RUN_TEST(test_retry_fixture_puts_key_and_pub_back);
    RUN_TEST(test_host_key_damaged_and_unreadable_have_own_codes);
    RUN_TEST(test_host_key_short_read_is_a_read_failure);
    RUN_TEST(test_host_key_wrong_size_is_damaged_without_a_read);
    RUN_TEST(test_autostart_one_failed_key_read_still_starts);
    RUN_TEST(test_autostart_two_failed_key_reads_still_start);
    RUN_TEST(test_autostart_three_failed_key_reads_refuse);
    RUN_TEST(test_autostart_short_key_read_is_retried);
    RUN_TEST(test_autostart_missing_key_is_generated_not_retried);
    RUN_TEST(test_autostart_damaged_key_is_not_retried);
    RUN_TEST(test_autostart_jitter_only_refusal_is_not_retried);
    RUN_TEST(test_autostart_entropy_refusal_from_key_load_is_not_retried);
    RUN_TEST(test_autostart_attempt_holds_shell_lock_wait_does_not);
    RUN_TEST(test_autostart_entry_retries_key_read_then_listens);
    RUN_TEST(test_autostart_entry_reads_stored_key_without_waiting);

    /* Leave the network as the suite found it: down again only if a test
     * of this suite brought it up. */
    if (rt.net_started) {
        if (net_is_up()) {
            (void)net_shutdown();
        }
        rt.net_started = false;
    }
    return UnityEnd();
}

#else
typedef int test_sshd_hostkey_retry_unused_t;
#endif
