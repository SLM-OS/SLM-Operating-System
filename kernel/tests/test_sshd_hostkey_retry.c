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
 * Tests on a live system (docs/testing.md): `ktest` can run this suite on a
 * board that has its host key, an sshd.conf and an operator.
 *   - The board's key file, its .pub file and sshd.conf are never opened.
 *     Each test begins the SSH test fixture (sshd_test.h): from rt_begin()
 *     to rt_end() the test's task gets the fixture's own files in
 *     host_key.c and sshd_autostart.c (KEY_FILE, PUB_FILE, CONF_FILE
 *     below), every other task keeps the real ones, and `sshd start`,
 *     `sshd stop` and `sshd regenerate-host-key` from another session are
 *     refused. rt_end() removes the fixture's files. No copy of the
 *     board's private key is ever in this file's memory; the buffers that
 *     hold the fixture's key are wiped on every path all the same.
 *   - The daemon is the operator's when it runs: every test is skipped, by
 *     name and with the reason, while sshd is running, a connection is
 *     open, or net_init() started again an sshd that `net stop` stopped.
 *     A test starts sshd only inside the fixture and stops it in rt_end().
 *   - The device fault and the three hooks act only on the fixture's task;
 *     any other task's reads, waits and key reads go through unchanged.
 *   - The network stack: the fixture brings up only a stack that is not
 *     initialised, and the suite's end shuts down only that one. Three
 *     tests take the stack down and up again in between. Under `ktest`
 *     they run only on a stack the fixture brought up, and never while a
 *     telnet session is open (net_cycle_would_cut_someone_off()); in the
 *     boot run, where nobody else uses the stack, they run on the stack
 *     the earlier suites left up.
 *   - Shared by every task for the length of a test, and put back by
 *     rt_end(): sshd's cached host key (dropped, so the next start reads
 *     its file) and, in two tests, the forced jitter-only RNG class.
 * Directories the suite had to make (/etc, /etc/ssh) stay.
 *
 * The suite needs /mnt/files and a network stack that comes up; where one
 * is missing (a board without a NIC or without carrier) its tests are
 * skipped by name. A run that is killed part-way is cleaned up by
 * test_sshd_hostkey_retry_reset(), which the next run calls first.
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
#include "../net/ssh/sshd_test.h"
#include "lfs.h"
#include "../include/shell_io_tcp.h"
#include "../include/shell_internal.h"
#include "../include/task.h"
#include "../include/sched.h"
#include "../include/timer.h"

#include <stdbool.h>
#include <stdint.h>

/* The fixture's own files (host_key.h, sshd_autostart_test.h). */
#define KEY_FILE     HOST_KEY_TEST_FILE_LFS
#define PUB_FILE     HOST_KEY_TEST_PUB_LFS
#define CONF_FILE    SSHD_CONF_TEST_LFS
#define RETRY_PORT   2397u
#define OTHER_PORT   2398u
#define NEVER        UINT32_MAX

/* What another session does during a wait between two attempts. */
enum rt_act {
    RT_ACT_NONE,
    RT_ACT_SSHD_STOP,           /* `sshd stop` */
    RT_ACT_SSHD_START_OTHER,    /* `sshd start <another port>` */
    RT_ACT_NET_DOWN,            /* `net stop` */
    RT_ACT_NET_RESTART,         /* `net restart` that works */
    RT_ACT_REGENERATE,          /* `sshd regenerate-host-key` */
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
    uint32_t act_at_wait;       /* during this wait, someone else acts; NEVER */
    enum rt_act act;            /* what they do */
    int      act_rc;
    const char *skip;           /* why the test cannot run here */
    bool     nested;            /* the caller had begun the fixture itself */
} rt;

/* The device fault and the hooks below are in place for every task while a
 * test runs, but act only on the fixture's: a read, a wait or a key read of
 * any other task goes through as if they were not there. */
static int rt_read(struct blkdev *dev, uint32_t block, uint32_t off,
                   void *buf, uint32_t size)
{
    if (rt.failing && sshd_test_fixture_task()) {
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
    if (!sshd_test_fixture_task()) {
        sleep_ms(ms);           /* somebody else's autostart: the real wait */
        return;
    }
    rt.waits++;
    rt.wait_ms = ms;
    if (!holds_shell_lock()) {
        rt.waits_lock_free++;
    }
    if (rt.waits == rt.heal_at_wait) {
        rt.failing = false;
    }
    if (rt.waits == rt.act_at_wait && rt.act != RT_ACT_NONE) {
        /* Under the shell mutation lock, as the command a telnet session
         * types during the wait runs. */
        const bool locked = shell_mutation_lock();
        if (rt.act == RT_ACT_SSHD_STOP) {
            rt.act_rc = sshd_stop();
        } else if (rt.act == RT_ACT_SSHD_START_OTHER) {
            rt.act_rc = sshd_start(OTHER_PORT);
        } else if (rt.act == RT_ACT_NET_RESTART) {
            rt.act_rc = net_shutdown();
            if (rt.act_rc == 0) {
                rt.act_rc = net_init();
            }
        } else if (rt.act == RT_ACT_REGENERATE) {
            static char cmd[] = "sshd", verb[] = "regenerate-host-key";
            char *argv[] = { cmd, verb, NULL };
            rt.act_rc = cmd_sshd(2, argv);
        } else {
            rt.act_rc = net_shutdown();
        }
        shell_mutation_unlock(locked);
    }
}

/* At the start of every attempt, before sshd_start(). */
static void rt_attempt(void)
{
    if (!sshd_test_fixture_task()) {
        return;
    }
    rt.attempts_seen++;
    if (holds_shell_lock()) {
        rt.attempts_locked++;
    }
}

/* The result of the read of the key's bytes. */
static int rt_key_read(int n)
{
    if (!sshd_test_fixture_task()) {
        return n;
    }
    rt.key_reads++;
    if (rt.key_reads > rt.bad_key_reads) {
        return n;
    }
    if (rt.bad_key_result != 0) {
        return rt.bad_key_result;
    }
    return (n > 0) ? n - 1 : n;
}

/* The fixture's files, named in full: this file opens and removes nothing
 * else on the mount. */
static const char *const rt_files[] = {
    HOST_KEY_TEST_FILE_LFS, HOST_KEY_TEST_TMP_LFS,
    HOST_KEY_TEST_PUB_LFS, HOST_KEY_TEST_PUB_TMP_LFS,
    SSHD_CONF_TEST_LFS,
};
#define RT_FILES (sizeof(rt_files) / sizeof(rt_files[0]))

static bool rt_file_exists(struct lfs_mount *files, const char *path)
{
    int fd = littlefs_file_open(files, path, LFS_O_RDONLY);
    if (fd >= 0) {
        (void)littlefs_file_close(files, fd);
    }
    return fd != LFS_ERR_NOENT;         /* unreadable counts as there */
}

/* True when none of the fixture's files is left. */
static bool rt_remove_files(struct lfs_mount *files)
{
    bool gone = true;
    for (size_t i = 0; i < RT_FILES; i++) {
        const int rc = littlefs_remove(files, rt_files[i]);
        if (rc != 0 && rc != LFS_ERR_NOENT) {
            gone = false;
        }
        if (rt_file_exists(files, rt_files[i])) {
            gone = false;
        }
    }
    return gone;
}

/* The faults and hooks of a test, taken away: after this every task reads
 * the device, waits and reads keys as before the test. */
static void rt_undo_faults(void)
{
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
}

/* Why a failed net_init() makes the suite's tests skip, or NULL when it
 * makes them fail. As test_net_init_live (#1347): a skip only without a NIC
 * driver (a platform or a build that has none) or without carrier; any
 * other failure with a driver registered is a failure. */
static const char *rt_net_init_skip(int rc, bool have_driver)
{
    if (!have_driver) {
        return "no NIC driver on this platform";
    }
    if (rc == NET_E_LINK_DOWN) {
        return "NIC present, no link at init: no carrier (cable or switch port)";
    }
    return NULL;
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
    /* A fixture the caller began itself (a test that plays the operator's
     * part inside it) is used as it is, with whatever daemon the caller
     * started in it; rt_end() then leaves it to the caller. */
    rt.nested = sshd_test_fixture_task();
    struct sshd_stats st;
    sshd_get_stats(&st);
    rt.skip = rt.nested ? NULL : sshd_test_busy();
    if (rt.skip != NULL) {
        return NULL;
    }
    if (!rt.nested && sshd_test_fixture_keeps_out()) {
        rt.skip = "another task owns the SSH test fixture";
        return NULL;
    }
    /* sshd_start() needs the stack, as autostart brings it up first. Only a
     * stack that is not initialised is brought up, and only that one is
     * shut down again when the suite ends: net_is_up() also asks for
     * carrier, so it cannot tell whose stack this is. */
    if (!net_is_initialized()) {
        const int rc = net_init();
        if (rc != 0) {
            const bool have_driver = net_get_driver() != NULL ||
                                     net_get_driver_class(NET_IF_ETH) != NULL ||
                                     net_get_driver_class(NET_IF_USB) != NULL;
            rt.skip = rt_net_init_skip(rc, have_driver);
            if (rt.skip == NULL) {
                unity_fail(__FILE__, __LINE__, "net_init failed with a NIC driver registered");
            }
            return NULL;
        }
        rt.net_started = true;
        /* net_init() starts again every listener the last net_shutdown()
         * stopped (`sshd start`, `net stop`, then `ktest`): that sshd is
         * the operator's. It keeps its key and is not stopped here; the
         * suite's end shuts the stack down again, which records its port
         * for the next net_init() as before. */
        sshd_get_stats(&st);
        if (st.running) {
            rt.skip = "net_init brought back an sshd that `net stop` had stopped; "
                      "the suite needs it stopped (`sshd stop` first)";
            return NULL;
        }
    }
    if (st.active != 0u) {
        rt.skip = "an SSH session is still open; the suite needs none";
        return NULL;
    }
    /* Nothing was changed up to here. From here on the task works on the
     * fixture's files, and nobody else starts or stops the daemon. */
    if (!sshd_test_fixture_begin()) {
        rt.skip = "no SSH test fixture here (another task owns it, or this is "
                  "not a test kernel)";
        return NULL;
    }
    (void)littlefs_mkdir(files, "/etc");
    (void)littlefs_mkdir(files, "/etc/ssh");
    if (!rt.nested && !rt_remove_files(files)) {
        sshd_test_fixture_end();
        unity_fail(__FILE__, __LINE__, "the fixture's files of an earlier run "
                                       "could not be removed");
        return NULL;
    }
    if (!rt.nested) {
        /* The next start reads the file. Not in a fixture the caller began:
         * the call also closes the listener (#1918), and that daemon and
         * its cached key are the caller's. */
        sshd_invalidate_hostkey();
    }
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
    rt.act_at_wait = NEVER;
    rt.act = RT_ACT_NONE;
    rt.act_rc = 0;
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
    bool cleared;               /* none of the fixture's files is left */
    bool net_back;              /* a network the test took down is up again */
    uint16_t port;              /* the port sshd listened on, if running */
};

/* Ends the faults, stops the fixture's daemon, removes the fixture's files
 * and ends the fixture. Call before any assertion. (A fixture the caller
 * began itself keeps its daemon and its files: they are the caller's.) */
static struct rt_ended rt_end(void)
{
    struct rt_ended e = { false, true, true, 0 };
    rt_undo_faults();
    struct sshd_stats st;
    sshd_get_stats(&st);
    e.running = st.running;
    e.port = st.running ? st.port : 0;
    if (st.running && !rt.nested) {
        (void)sshd_stop();
    }
    /* A test that took the network down during a wait brings it up again
     * (sshd is stopped, so nothing of it is recorded for a restore). */
    if ((rt.act == RT_ACT_NET_DOWN || rt.act == RT_ACT_NET_RESTART) &&
        !net_is_initialized()) {
        e.net_back = net_init() == 0;
    }
    rt.act = RT_ACT_NONE;
    rt.act_at_wait = NEVER;
    if (rt.files && !rt.nested) {
        e.cleared = rt_remove_files(rt.files);
    }
    rt.files = NULL;
    if (!rt.nested) {
        /* sshd's cached copy of the fixture's key: the operator's next
         * `sshd start` reads the board's file. (The daemon is stopped; the
         * call would close a listener too, #1918.) */
        sshd_invalidate_hostkey();
        sshd_test_fixture_end();
    }
    rt.nested = false;
    return e;
}

/* What a run of this suite that did not end left behind (test_harness.c
 * calls this for a run whose task is gone, before the next run starts).
 * The daemon is stopped only when the dead run's fixture is still recorded
 * and sshd listens on one of the suite's two ports: then the dead run
 * started it, since nobody else could while its task lived. */
void test_sshd_hostkey_retry_reset(void)
{
    rt_undo_faults();
    if (sshd_test_fixture_abandoned()) {
        const uint16_t port = sshd_listen_port();
        if (sshd_listening() && (port == RETRY_PORT || port == OTHER_PORT)) {
            (void)sshd_stop();
        }
        sshd_invalidate_hostkey();
    }
    const char *sub;
    struct lfs_mount *files = vfs_get_mount_ctx("/mnt/files", &sub);
    if (files != NULL) {
        (void)rt_remove_files(files);
    }
    if ((rt.act == RT_ACT_NET_DOWN || rt.act == RT_ACT_NET_RESTART) &&
        !net_is_initialized()) {
        (void)net_init();       /* the dead run took the stack down */
    }
    rt.act = RT_ACT_NONE;
    rt.act_at_wait = NEVER;
    rt.heal_at_wait = NEVER;
    rt.files = NULL;
    rt.nested = false;
    rt.skip = NULL;
    if (rt.net_started) {       /* a stack the dead run brought up */
        if (net_is_initialized()) {
            (void)net_shutdown();
        }
        rt.net_started = false;
    }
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

/* A stored key that loads; its bytes in `key`. Inside the fixture this is
 * the fixture's own key file, which rt_end() removes. */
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
    const bool is = n == (int)HOST_KEY_RAW_BUF_LEN &&
                    memcmp(now, key, HOST_KEY_RAW_BUF_LEN) == 0;
    secure_zero(now, sizeof(now));
    return is;
}

struct outcome {
    int      rc;
    uint32_t attempts;
    uint32_t waits;
    uint32_t wait_ms;
    uint32_t failed_reads;
    bool     running;
    bool     cleared;           /* none of the fixture's files is left */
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
    o->cleared = e.cleared;
    secure_zero(key, sizeof(key));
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
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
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
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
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
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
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
    const bool new_key = memcmp(now, key, sizeof(key)) != 0;
    const struct rt_ended e = rt_end();
    secure_zero(key, sizeof(key));
    secure_zero(now, sizeof(now));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, removed);
    TEST_ASSERT_TRUE_MESSAGE(seeded, "boot is not seeded; no key can be made");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_TRUE(e.running);
    TEST_ASSERT_EQUAL_INT((int)HOST_KEY_RAW_BUF_LEN, n);
    TEST_ASSERT_TRUE_MESSAGE(new_key, "the removed key is back; no new key was made");
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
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
    secure_zero(key, sizeof(key));
    secure_zero(now, sizeof(now));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(SSHD_E_NO_HOSTKEY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(e.running, "sshd started with a damaged host key");
    TEST_ASSERT_TRUE_MESSAGE(same, "the damaged key file was changed");
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
}

/* A host key invalidated while sshd_start() reads the file (`sshd
 * regenerate-host-key` in another session during the load) is not a failed
 * read: the start is refused once with SSHD_E_NO_HOSTKEY and autostart does
 * not try again, which would start sshd against that request. The key file
 * is read whole and well here; the hook that sees the read's result
 * invalidates the cached key as the other session would. */
static int rt_key_read_invalidates(int n)
{
    if (!sshd_test_fixture_task()) {
        return n;
    }
    rt.key_reads++;
    if (rt.key_reads == 1u) {
        sshd_invalidate_hostkey();
    }
    return n;
}

static void test_autostart_key_invalidated_during_load_is_not_retried(void)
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
    host_key_test_set_read_result_hook(rt_key_read_invalidates);

    const int rc = sshd_autostart_test_start(RETRY_PORT, &attempts);
    const uint32_t waits = rt.waits;
    const uint32_t reads = rt.key_reads;
    const bool cached = sshd_internal_public_key() != NULL;
    const bool key_kept = key_file_is(files, key);
    const struct rt_ended e = rt_end();
    secure_zero(key, sizeof(key));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_TRUE_MESSAGE(reads == 1u, "the key file was not read exactly once");
    TEST_ASSERT_EQUAL_INT(SSHD_E_NO_HOSTKEY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(e.running, "sshd started with a key invalidated during its load");
    TEST_ASSERT_FALSE_MESSAGE(cached, "a key read before the invalidation was cached");
    TEST_ASSERT_TRUE_MESSAGE(key_kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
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
    secure_zero(key, sizeof(key));
    secure_zero(got, sizeof(got));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_TRUE_MESSAGE(failed_reads > 0, "no read of the device failed");
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_LOAD, unreadable);
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_DAMAGED, damaged);
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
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
    secure_zero(key, sizeof(key));
    secure_zero(got, sizeof(got));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_UINT32(1, reads);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_LOAD, rc);
    TEST_ASSERT_TRUE_MESSAGE(wiped, "part of the key was left in the caller's buffer");
    TEST_ASSERT_TRUE_MESSAGE(kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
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
    secure_zero(key, sizeof(key));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(2, attempts);
    TEST_ASSERT_EQUAL_UINT32(1, waits);
    TEST_ASSERT_EQUAL_UINT32(2, reads);
    TEST_ASSERT_TRUE_MESSAGE(e.running, "sshd is not running after the retry");
    TEST_ASSERT_TRUE_MESSAGE(serves_stored, "sshd does not use the stored key");
    TEST_ASSERT_TRUE_MESSAGE(kept, "the key file changed");
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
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
    secure_zero(key, sizeof(key));
    secure_zero(got, sizeof(got));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_DAMAGED, load);
    TEST_ASSERT_EQUAL_INT(SSHD_E_NO_HOSTKEY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_EQUAL_UINT32(0, reads);
    TEST_ASSERT_FALSE_MESSAGE(e.running, "sshd started with a damaged host key");
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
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
    secure_zero(key, sizeof(key));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_E_ENTROPY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(e.running, "sshd started on a jitter-only boot");
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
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
    secure_zero(key, sizeof(key));
    secure_zero(now, sizeof(now));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(0, removed);
    TEST_ASSERT_TRUE_MESSAGE(seeded, "boot is not seeded; the first gate refuses");
    TEST_ASSERT_EQUAL_INT(SSHD_E_ENTROPY, rc);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(0, waits);
    TEST_ASSERT_FALSE_MESSAGE(e.running, "sshd started after the entropy refusal");
    TEST_ASSERT_TRUE_MESSAGE(n == -1, "a key was written");
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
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
    secure_zero(key, sizeof(key));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_E_HOSTKEY_READ, rc);
    TEST_ASSERT_EQUAL_UINT32(3, attempts);
    TEST_ASSERT_EQUAL_UINT32(3, seen);
    TEST_ASSERT_EQUAL_UINT32(3, locked);
    TEST_ASSERT_EQUAL_UINT32(2, waits);
    TEST_ASSERT_EQUAL_UINT32(2, waits_free);
    TEST_ASSERT_FALSE_MESSAGE(left_locked, "the shell lock is still held afterwards");
    TEST_ASSERT_TRUE_MESSAGE(e.cleared, "the fixture's files were left behind");
}

/* sshd_autostart() itself, the function the boot calls: enabled by
 * sshd.conf on a seeded boot, with the first `bad_reads` reads of the key's
 * bytes failing. (The device stays healthy, so the config is read.) */
struct real_outcome {
    bool     have_key, conf_written;
    bool     listening;
    uint16_t port;
    uint32_t attempts_seen, waits, wait_ms, key_reads;
    bool     serves_stored, key_kept, cleared;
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
    o->cleared = rt_end().cleared;
    secure_zero(key, sizeof(key));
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
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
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
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
}

/* Leave the network as the suite found it: down again only if a test of
 * this suite brought it up (whether or not it has carrier now). */
static void rt_suite_net_end(void)
{
    if (rt.net_started) {
        if (net_is_initialized()) {
            (void)net_shutdown();
        }
        rt.net_started = false;
    }
}

/* The fixture itself. Before and after it the test's task would open the
 * board's key file (host_key.c says which file a task uses; the board's is
 * never opened here); inside it the task gets the fixture's file. A test
 * that makes a key (and so its .pub), damages the key and writes an
 * sshd.conf did all of that to the fixture's files, and rt_end() leaves
 * none of them and no fixture. */
static void test_retry_fixture_uses_its_own_files(void)
{
#if defined(ENABLE_BOOT_TESTS)
    static const char junk[] = "0123456789";
    uint8_t made[HOST_KEY_RAW_BUF_LEN];
    const bool own_before = strcmp(host_key_test_file(), KEY_FILE) == 0;
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    const bool own_during = strcmp(host_key_test_file(), KEY_FILE) == 0;
    const bool empty_at_start = !rt_file_exists(files, KEY_FILE) &&
                                !rt_file_exists(files, PUB_FILE) &&
                                !rt_file_exists(files, CONF_FILE);
    const int regen = host_key_regenerate(made);
    const bool key_made = key_file_is(files, made);
    const bool pub_made = rt_file_exists(files, PUB_FILE);
    const int put = littlefs_put_file(files, KEY_FILE, junk, sizeof(junk) - 1);
    const int conf_put = littlefs_put_file(files, CONF_FILE, junk, sizeof(junk) - 1);
    const bool cleared = rt_end().cleared;
    secure_zero(made, sizeof(made));
    bool left = false;
    for (size_t i = 0; i < RT_FILES; i++) {
        left = left || rt_file_exists(files, rt_files[i]);
    }
    const bool own_after = strcmp(host_key_test_file(), KEY_FILE) == 0;
    const bool fixture_left = sshd_test_fixture_task();

    TEST_ASSERT_FALSE_MESSAGE(own_before, "a task without the fixture uses its key file");
    TEST_ASSERT_TRUE_MESSAGE(own_during, "the fixture's task does not use the fixture's key file");
    TEST_ASSERT_TRUE(empty_at_start);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, regen);
    TEST_ASSERT_TRUE_MESSAGE(key_made, "the new key is not in the fixture's file");
    TEST_ASSERT_TRUE_MESSAGE(pub_made, "the new key's .pub is not the fixture's file");
    TEST_ASSERT_EQUAL_INT(0, put);
    TEST_ASSERT_EQUAL_INT(0, conf_put);
    TEST_ASSERT_TRUE(cleared);
    TEST_ASSERT_FALSE_MESSAGE(left, "a file of the fixture was left behind");
    TEST_ASSERT_FALSE_MESSAGE(own_after, "the task still uses the fixture's key file afterwards");
    TEST_ASSERT_FALSE_MESSAGE(fixture_left, "the fixture was not ended");
#else
    TEST_IGNORE_MESSAGE("needs a test kernel");
#endif
}

/* A setup that fails changes nothing (a failed rt_begin() used to return
 * with a copy of the board's key still in memory; there is no such copy
 * any more, and nothing else is left either). Another task owns the
 * SSH test fixture here, so rt_begin() must refuse: with a reason, the
 * device's operations and the three hooks as they were, no file made, and
 * the other task's fixture untouched. */
#if defined(ENABLE_BOOT_TESTS)
static struct {
    volatile bool ready, release, done;
    bool          began;
} rt_other;

static void rt_other_task(void *arg)
{
    (void)arg;
    rt_other.began = sshd_test_fixture_begin();
    rt_other.ready = true;
    for (uint32_t ms = 0; ms < 10000u && !rt_other.release; ms += 10u) {
        sleep_ms(10);
    }
    sshd_test_fixture_end();
    rt_other.done = true;
    task_exit();
}

static void test_retry_fixture_failed_setup_changes_nothing(void)
{
    /* Can the suite run here at all? */
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    (void)rt_end();
    struct blkdev *dev = littlefs_mount_device(files);
    const struct blkdev_ops *ops_before = dev->ops;

    memset(&rt_other, 0, sizeof(rt_other));
    struct task *t = task_create_with_priority("rt_other", rt_other_task, NULL,
                                               TASK_PRIORITY_NORMAL);
    if (t == NULL) {
        TEST_FAIL_MESSAGE("no task");
    }
    const uint32_t gen = t->generation;     /* before the add: see smp.h */
    scheduler_add_task(t);
    for (uint32_t ms = 0; ms < 2000u && !rt_other.ready; ms += 10u) {
        sleep_ms(10);
    }
    const bool other_owns = rt_other.ready && rt_other.began;

    const bool began = rt_begin() != NULL;
    const bool reason = rt.skip != NULL;
    if (began) {
        (void)rt_end();
    }
    rt.skip = NULL;
    const bool ops_same = dev->ops == ops_before;
    const bool mine = sshd_test_fixture_task();
    const bool still_theirs = sshd_test_fixture_keeps_out();
    bool made = false;
    for (size_t i = 0; i < RT_FILES; i++) {
        made = made || rt_file_exists(files, rt_files[i]);
    }
    /* With no hook left in place a wait is the real one: this task is not
     * the fixture's, so rt_wait() would not count it either way; the
     * counter shows that no hook of this file ran at all. */
    const uint32_t waits_before = rt.waits;
    uint32_t attempts = 0;
    /* Only while the other task's fixture keeps this task out: without it
     * the start would be a real one, on the board's own key. */
    const bool asked = other_owns && !began && still_theirs;
    const int refused = asked ? sshd_autostart_test_start(RETRY_PORT, &attempts) : 0;
    const uint32_t waits_after = rt.waits;
    const bool listening = sshd_listening();
    if (asked && listening) {
        (void)sshd_stop();              /* not refused: don't leave it up */
    }

    rt_other.release = true;
    for (uint32_t ms = 0; ms < 2000u && !rt_other.done; ms += 10u) {
        sleep_ms(10);
    }
    const bool ended = rt_other.done;
    if (!ended) {
        /* It holds no lock where it waits (sleep_ms), so a kill ends it. */
        (void)task_kill(t, gen);
        for (uint32_t ms = 0; ms < 2000u && !task_is_over(t, gen); ms += 10u) {
            sleep_ms(10);
        }
        sshd_test_fixture_forget();
    }

    TEST_ASSERT_TRUE_MESSAGE(other_owns, "the other task did not get the fixture");
    TEST_ASSERT_FALSE_MESSAGE(began, "the fixture began beside another task's");
    TEST_ASSERT_TRUE_MESSAGE(reason, "the refused setup gave no reason");
    TEST_ASSERT_TRUE_MESSAGE(ops_same, "the refused setup left its device fault in place");
    TEST_ASSERT_FALSE_MESSAGE(mine, "the refused setup took the fixture");
    TEST_ASSERT_TRUE_MESSAGE(still_theirs, "the other task lost its fixture");
    TEST_ASSERT_FALSE_MESSAGE(made, "the refused setup made a file");
    TEST_ASSERT_EQUAL_INT(SSHD_E_TEST_FIXTURE, refused);
    TEST_ASSERT_EQUAL_UINT32(1, attempts);
    TEST_ASSERT_EQUAL_UINT32(waits_before, waits_after);
    TEST_ASSERT_FALSE_MESSAGE(listening, "sshd was started beside another task's fixture");
    TEST_ASSERT_TRUE(ended);
}
#endif

/* A failed net_init() is a skip without a NIC driver, whatever the code,
 * and with a driver only when the code says there is no carrier. */
static void test_retry_fixture_skips_only_without_nic_or_carrier(void)
{
    TEST_ASSERT_NOT_NULL_MESSAGE(rt_net_init_skip(NET_E_LINK_DOWN, false),
                                 "no NIC driver must be a skip");
    TEST_ASSERT_NOT_NULL_MESSAGE(rt_net_init_skip(-1, false),
                                 "no NIC driver must be a skip, whatever net_init returned");
    TEST_ASSERT_NOT_NULL_MESSAGE(rt_net_init_skip(NET_E_LINK_DOWN, true),
                                 "a NIC without carrier must be a skip");
    TEST_ASSERT_TRUE_MESSAGE(rt_net_init_skip(-1, true) == NULL,
                             "a failed init of a NIC that is there must fail the test");
    TEST_ASSERT_TRUE(rt_net_init_skip(NET_E_LINK_DOWN, false) !=
                     rt_net_init_skip(NET_E_LINK_DOWN, true));
}

/* The suite's end leaves up a network that the fixture did not initialise
 * (the boot run's stack, or the operator's). */
static void test_retry_suite_end_keeps_network_it_did_not_start(void)
{
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    (void)rt_end();
    const bool owned = rt.net_started;
    const bool up_before = net_is_initialized();
    rt.net_started = false;             /* somebody else's stack */
    rt_suite_net_end();
    const bool kept = net_is_initialized();
    rt.net_started = owned;

    TEST_ASSERT_TRUE(up_before);
    TEST_ASSERT_TRUE_MESSAGE(kept, "the suite shut down a network it had not initialised");
}

/* Three tests take the network down and bring it up again. net_shutdown()
 * aborts every TCP connection, so under `ktest` they run only on a stack
 * the fixture itself brought up (the operator's stack is left alone), and
 * never with a telnet session open: skipped by name otherwise. SSH
 * sessions make the whole suite skip. In the boot run, which has no
 * operator and no session, they run on the stack the earlier suites left
 * up, as test_net_shutdown_* in test_net.c do. */
static const char *net_cycle_skip_reason(bool is_ktest, bool stack_is_the_suites,
                                         uint32_t telnet_sessions)
{
    /* Under `ktest` the stack is the operator's unless the fixture brought
     * it up: the test then leaves it alone. (The boot run has no operator:
     * there the tests run on the stack the earlier suites left up.) */
    if (is_ktest && !stack_is_the_suites) {
        return "this test restarts the network, and the stack that is up was "
               "not brought up by the suite; run it with the network stopped "
               "(`net stop`, from the serial console)";
    }
    return (telnet_sessions != 0u)
               ? "a telnet session is open and this test restarts the network; "
                 "run it from the serial console with no telnet session open"
               : NULL;
}

static const char *net_cycle_would_cut_someone_off(void)
{
    return net_cycle_skip_reason(test_harness_run_is_ktest(), rt.net_started,
                                 shell_io_tcp_active_count());
}

/* The rule itself, case by case: the boot run never has the `ktest` case,
 * so without this test nothing would show it. */
static void test_retry_net_cycle_under_ktest_only_on_own_stack(void)
{
    const char *ktest_operators = net_cycle_skip_reason(true, false, 0u);
    const char *ktest_own = net_cycle_skip_reason(true, true, 0u);
    const char *ktest_own_telnet = net_cycle_skip_reason(true, true, 1u);
    const char *boot = net_cycle_skip_reason(false, false, 0u);
    const char *boot_telnet = net_cycle_skip_reason(false, false, 1u);

    TEST_ASSERT_NOT_NULL_MESSAGE(ktest_operators,
                                 "under ktest the operator's stack would be restarted");
    TEST_ASSERT_TRUE_MESSAGE(ktest_own == NULL,
                             "under ktest the suite's own stack is not used");
    TEST_ASSERT_NOT_NULL_MESSAGE(ktest_own_telnet,
                                 "a telnet session would be cut off under ktest");
    TEST_ASSERT_TRUE_MESSAGE(boot == NULL, "the boot run does not use the stack that is up");
    TEST_ASSERT_NOT_NULL_MESSAGE(boot_telnet, "a telnet session would be cut off");
    TEST_ASSERT_TRUE_MESSAGE(ktest_operators != ktest_own_telnet,
                             "the two reasons are told apart");
}

/* What a command typed in another session during a wait leaves behind. */
struct lifecycle_outcome {
    bool     have_key;
    int      rc, act_rc;
    uint32_t attempts, waits;
    bool     running, cleared, net_back, net_down_at_end;
    bool     key_changed;       /* the key file holds another key afterwards */
    uint16_t port;
};

/* The key cannot be read until the `at_wait`th wait; during that wait the
 * device recovers and another session runs `act`. Without the checks the
 * next attempt would then start sshd on RETRY_PORT. */
static bool run_lifecycle(enum rt_act act, uint32_t at_wait, struct lifecycle_outcome *o)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
    struct lfs_mount *files = rt_begin();
    if (!files) {
        return false;
    }
    if (act == RT_ACT_NET_DOWN || act == RT_ACT_NET_RESTART) {
        rt.skip = net_cycle_would_cut_someone_off();
        if (rt.skip != NULL) {
            (void)rt_end();
            return false;
        }
    }
    o->have_key = stored_key(key);
    sshd_invalidate_hostkey();
    rt.heal_at_wait = at_wait;
    rt.act_at_wait = at_wait;
    rt.act = act;
    rt.failing = true;
    o->rc = sshd_autostart_test_start(RETRY_PORT, &o->attempts);
    rt.failing = false;
    o->act_rc = rt.act_rc;
    o->waits = rt.waits;
    o->net_down_at_end = !net_is_initialized();
    o->key_changed = rt_file_exists(files, KEY_FILE) && !key_file_is(files, key);
    const struct rt_ended e = rt_end();
    o->running = e.running;
    o->port = e.port;
    o->cleared = e.cleared;
    o->net_back = e.net_back;
    secure_zero(key, sizeof(key));
    return true;
}

/* A `net restart` that works during a wait changes nothing for autostart:
 * the stack is up again and nobody started or stopped sshd, so the next
 * attempt runs and sshd listens on autostart's port. */
static void test_autostart_keeps_trying_after_net_restart_during_wait(void)
{
    struct lifecycle_outcome o;
    if (!run_lifecycle(RT_ACT_NET_RESTART, 1, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE(o.have_key);
    TEST_ASSERT_TRUE_MESSAGE(o.act_rc == 0, "the restart during the wait failed");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, o.rc);
    TEST_ASSERT_EQUAL_UINT32(2, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(1, o.waits);
    TEST_ASSERT_TRUE_MESSAGE(o.running, "sshd is not running after the retry");
    TEST_ASSERT_EQUAL_UINT32(RETRY_PORT, o.port);
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
}

/* `sshd stop` during the first wait stays a stop: autostart gives way
 * instead of starting sshd again 200 ms later. */
static void test_autostart_gives_way_to_stop_during_first_wait(void)
{
    struct lifecycle_outcome o;
    if (!run_lifecycle(RT_ACT_SSHD_STOP, 1, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE(o.have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_OK, o.act_rc);
    TEST_ASSERT_EQUAL_INT(SSHD_AUTOSTART_E_SUPERSEDED, o.rc);
    TEST_ASSERT_EQUAL_UINT32(1, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(1, o.waits);
    TEST_ASSERT_FALSE_MESSAGE(o.running, "autostart undid the `sshd stop`");
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
}

/* The same during the second wait: two attempts, no third. */
static void test_autostart_gives_way_to_stop_during_second_wait(void)
{
    struct lifecycle_outcome o;
    if (!run_lifecycle(RT_ACT_SSHD_STOP, 2, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE(o.have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_OK, o.act_rc);
    TEST_ASSERT_EQUAL_INT(SSHD_AUTOSTART_E_SUPERSEDED, o.rc);
    TEST_ASSERT_EQUAL_UINT32(2, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(2, o.waits);
    TEST_ASSERT_FALSE_MESSAGE(o.running, "autostart undid the `sshd stop`");
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
}

/* `sshd regenerate-host-key` during a wait, the command itself: it makes a
 * new key and leaves sshd stopped ("run `sshd start`"), and autostart gives
 * way to it instead of starting sshd with the new key 200 ms later. */
static void test_autostart_gives_way_to_regenerate_host_key_during_wait(void)
{
    struct lifecycle_outcome o;
    if (!run_lifecycle(RT_ACT_REGENERATE, 1, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE(o.have_key);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, o.act_rc);
    TEST_ASSERT_TRUE_MESSAGE(o.key_changed, "`sshd regenerate-host-key` made no new key");
    TEST_ASSERT_EQUAL_INT(SSHD_AUTOSTART_E_SUPERSEDED, o.rc);
    TEST_ASSERT_EQUAL_UINT32(1, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(1, o.waits);
    TEST_ASSERT_FALSE_MESSAGE(o.running, "autostart started sshd after the regenerate");
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
}

/* `sshd start <another port>` during a wait: sshd stays on that port and
 * autostart makes no further attempt. */
static void test_autostart_gives_way_to_start_on_another_port(void)
{
    struct lifecycle_outcome o;
    if (!run_lifecycle(RT_ACT_SSHD_START_OTHER, 1, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE(o.have_key);
    TEST_ASSERT_TRUE_MESSAGE(o.act_rc == SSHD_OK, "the start typed during the wait failed");
    TEST_ASSERT_EQUAL_INT(SSHD_AUTOSTART_E_SUPERSEDED, o.rc);
    TEST_ASSERT_EQUAL_UINT32(1, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(1, o.waits);
    TEST_ASSERT_TRUE_MESSAGE(o.running, "the sshd started during the wait is gone");
    TEST_ASSERT_EQUAL_UINT32(OTHER_PORT, o.port);
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
}

/* `net stop` during a wait: no listener is made on a stack that is down. */
static void test_autostart_stops_when_network_goes_down_during_wait(void)
{
    struct lifecycle_outcome o;
    if (!run_lifecycle(RT_ACT_NET_DOWN, 1, &o)) {
        RT_SKIP_OR_FAILED();
    }
    TEST_ASSERT_TRUE(o.have_key);
    TEST_ASSERT_EQUAL_INT(0, o.act_rc);
    TEST_ASSERT_EQUAL_INT(SSHD_AUTOSTART_E_NET_DOWN, o.rc);
    TEST_ASSERT_EQUAL_UINT32(1, o.attempts);
    TEST_ASSERT_EQUAL_UINT32(1, o.waits);
    TEST_ASSERT_TRUE_MESSAGE(o.net_down_at_end, "the network came back by itself");
    TEST_ASSERT_FALSE_MESSAGE(o.running, "sshd listens on a network that is down");
    TEST_ASSERT_TRUE_MESSAGE(o.net_back, "the test could not bring the network back");
    TEST_ASSERT_TRUE_MESSAGE(o.cleared, "the fixture's files were left behind");
}

/* An sshd that `net stop` stopped is the operator's: net_init() starts it
 * again, so a fixture that brings the network up must look again before it
 * touches anything. It keeps the daemon and its key, skips, and the suite's
 * end shuts down the stack it brought up, which leaves the listener
 * recorded for the next net_init() as it was. */
static void test_retry_fixture_leaves_listener_net_init_restores(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
    struct lfs_mount *files = rt_begin();
    if (!files) {
        RT_SKIP_OR_FAILED();
    }
    (void)rt_end();
    rt.skip = net_cycle_would_cut_someone_off();
    if (rt.skip != NULL) {
        RT_SKIP_OR_FAILED();
    }
    const bool owned_before = rt.net_started;
    /* The operator's part is played inside a fixture the test begins
     * itself: the daemon it starts serves the fixture's key, and nobody
     * else can start or stop sshd meanwhile. rt_begin() below finds the
     * fixture begun and leaves it, and its daemon, to this test. */
    if (!sshd_test_fixture_begin()) {
        TEST_IGNORE_MESSAGE("another task owns the SSH test fixture");
    }

    const bool locked = shell_mutation_lock();
    const bool have_key = stored_key(key);
    sshd_invalidate_hostkey();
    /* The operator: `sshd start`, then `net stop`. */
    const int started = have_key ? sshd_start(OTHER_PORT) : -1;
    const bool served = serves(key);
    const int down = net_shutdown();
    const bool stopped_by_net = !sshd_listening() && !net_is_initialized();
    rt.net_started = false;

    /* `ktest`: the fixture brings the network up. */
    const bool began = rt_begin() != NULL;
    const bool skipped = !began && rt.skip != NULL;
    if (began) {
        (void)rt_end();
    }
    const bool listening = sshd_listening();
    const uint16_t port = sshd_listen_port();
    const bool key_kept = serves(key);
    const bool owns_net = rt.net_started;
    rt_suite_net_end();
    const bool down_again = !net_is_initialized();
    const bool closed_again = !sshd_listening();

    /* The operator's `net start`: the listener is still recorded. */
    const int up = net_init();
    const bool back = sshd_listening() && sshd_listen_port() == OTHER_PORT;
    (void)sshd_stop();
    sshd_invalidate_hostkey();
    rt.net_started = owned_before;
    rt.skip = NULL;
    rt.nested = false;
    const bool as_found = rt_remove_files(files);
    shell_mutation_unlock(locked);
    sshd_test_fixture_end();
    secure_zero(key, sizeof(key));

    TEST_ASSERT_TRUE(have_key);
    TEST_ASSERT_EQUAL_INT(SSHD_OK, started);
    TEST_ASSERT_TRUE(served);
    TEST_ASSERT_EQUAL_INT(0, down);
    TEST_ASSERT_TRUE(stopped_by_net);
    TEST_ASSERT_FALSE_MESSAGE(began, "the fixture ran over the restored sshd");
    TEST_ASSERT_TRUE_MESSAGE(skipped, "the fixture gave no skip reason");
    TEST_ASSERT_TRUE_MESSAGE(listening, "the restored sshd was stopped");
    TEST_ASSERT_EQUAL_UINT32(OTHER_PORT, port);
    TEST_ASSERT_TRUE_MESSAGE(key_kept, "the restored sshd lost its host key");
    TEST_ASSERT_TRUE_MESSAGE(owns_net, "the fixture did not record that it brought the network up");
    TEST_ASSERT_TRUE_MESSAGE(down_again, "the suite left up a network it brought up");
    TEST_ASSERT_TRUE(closed_again);
    TEST_ASSERT_EQUAL_INT(0, up);
    TEST_ASSERT_TRUE_MESSAGE(back, "the listener was not recorded for the next net_init");
    TEST_ASSERT_TRUE(as_found);
}

int test_suite_sshd_hostkey_retry(void)
{
    UnityBegin("sshd autostart: host-key read retry (#1719)");

    RUN_TEST(test_retry_fixture_uses_its_own_files);
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_retry_fixture_failed_setup_changes_nothing);
#endif
    RUN_TEST(test_retry_fixture_leaves_listener_net_init_restores);
    RUN_TEST(test_retry_fixture_skips_only_without_nic_or_carrier);
    RUN_TEST(test_retry_suite_end_keeps_network_it_did_not_start);
    RUN_TEST(test_retry_net_cycle_under_ktest_only_on_own_stack);
    RUN_TEST(test_host_key_damaged_and_unreadable_have_own_codes);
    RUN_TEST(test_host_key_short_read_is_a_read_failure);
    RUN_TEST(test_host_key_wrong_size_is_damaged_without_a_read);
    RUN_TEST(test_autostart_one_failed_key_read_still_starts);
    RUN_TEST(test_autostart_two_failed_key_reads_still_start);
    RUN_TEST(test_autostart_three_failed_key_reads_refuse);
    RUN_TEST(test_autostart_short_key_read_is_retried);
    RUN_TEST(test_autostart_missing_key_is_generated_not_retried);
    RUN_TEST(test_autostart_damaged_key_is_not_retried);
    RUN_TEST(test_autostart_key_invalidated_during_load_is_not_retried);
    RUN_TEST(test_autostart_jitter_only_refusal_is_not_retried);
    RUN_TEST(test_autostart_entropy_refusal_from_key_load_is_not_retried);
    RUN_TEST(test_autostart_attempt_holds_shell_lock_wait_does_not);
    RUN_TEST(test_autostart_entry_retries_key_read_then_listens);
    RUN_TEST(test_autostart_entry_reads_stored_key_without_waiting);
    RUN_TEST(test_autostart_gives_way_to_stop_during_first_wait);
    RUN_TEST(test_autostart_gives_way_to_stop_during_second_wait);
    RUN_TEST(test_autostart_gives_way_to_regenerate_host_key_during_wait);
    RUN_TEST(test_autostart_gives_way_to_start_on_another_port);
    RUN_TEST(test_autostart_stops_when_network_goes_down_during_wait);
    RUN_TEST(test_autostart_keeps_trying_after_net_restart_during_wait);

    rt_suite_net_end();
    return UnityEnd();
}

#else
typedef int test_sshd_hostkey_retry_unused_t;
#endif
