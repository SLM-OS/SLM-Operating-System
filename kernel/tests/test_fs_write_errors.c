/*
 * test_fs_write_errors.c - writers report a failed close or sync (#1579)
 *
 * LittleFS keeps the end of a file in its cache until the close, so a write the
 * card refuses can show up only there. Each test runs one command again and
 * again on a RAM disk whose 1st, 2nd, 3rd, ... write operation (program, erase
 * or sync) fails, until a run gets by without reaching the failing one. Every
 * run has to end in one of two ways: the command returned 0 and the file holds
 * the new content, or it returned an error and did not claim success.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/blkdev.h"
#include "../include/littlefs_slm.h"
#include "../include/littlefs_vfs.h"
#include "../include/ramdisk.h"
#include "../include/shell.h"
#include "../include/shell_io.h"
#include "../include/shell_session.h"
#include "../include/string.h"
#include "../include/task.h"
#include "../include/uart.h"
#include "../include/vfs.h"
#if defined(NET_SSHD)
#include "../net/ssh/host_key.h"
#include "../net/ssh/passwd.h"
#endif
#include <stdbool.h>
#include <stdint.h>

extern char *strstr(const char *haystack, const char *needle);

#define MNT        "/mnt/werr"
#define MAX_OPS    200u         /* no command here needs that many */
#define ALWAYS     UINT32_MAX

/* ---- A block device that fails on request ---- */

static struct {
    struct blkdev *dev;
    const struct blkdev_ops *real;
    struct blkdev_ops ops;
    uint32_t fail_at;           /* write operation that fails, ALWAYS, 0 = none */
    uint32_t count;             /* write operations since arm() */
    bool hit;
    bool hit_sync;              /* the one that failed was a sync */
} bad;

static bool op_fails(bool is_sync)
{
    bad.count++;
    if (bad.fail_at == ALWAYS || bad.count == bad.fail_at) {
        bad.hit = true;
        bad.hit_sync = is_sync;
        return true;
    }
    return false;
}

static int bad_prog(struct blkdev *dev, uint32_t block, uint32_t off,
                    const void *buf, uint32_t size)
{
    return op_fails(false) ? BLKDEV_ERR_IO : bad.real->prog(dev, block, off, buf, size);
}

static int bad_erase(struct blkdev *dev, uint32_t block)
{
    return op_fails(false) ? BLKDEV_ERR_IO : bad.real->erase(dev, block);
}

static int bad_sync(struct blkdev *dev)
{
    return op_fails(true) ? BLKDEV_ERR_IO : bad.real->sync(dev);
}

static void arm(uint32_t fail_at)
{
    bad.count = 0;
    bad.hit = false;
    bad.fail_at = fail_at;
}

static void bad_detach(void)
{
    bad.dev->ops = bad.real;
    bad.dev = NULL;
}

static void bad_attach(struct blkdev *dev)
{
    if (bad.dev) {
        bad_detach();       /* left by a test that failed */
    }
    bad.dev = dev;
    bad.real = dev->ops;
    bad.ops = *dev->ops;
    bad.ops.prog = bad_prog;
    bad.ops.erase = bad_erase;
    bad.ops.sync = bad_sync;
    arm(0);
    dev->ops = &bad.ops;
}

/* ---- A shell session that records the output and sends an upload ---- */

static struct {
    char     out[1024];
    size_t   len;
    const char *payload;        /* what read_buf delivers, then "closed" */
    size_t   payload_left;
    bool     fail_after_read;   /* the card fails once all of the payload was read */
} peer;

static void peer_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && peer.len + 1 < sizeof(peer.out); i++) {
        peer.out[peer.len++] = buf[i];
    }
    peer.out[peer.len] = '\0';
}

static int peer_read_buf(struct shell_io *io, char *dst, int max_len)
{
    (void)io;
    if (peer.payload_left == 0) {
        return -1;
    }
    size_t n = peer.payload_left < (size_t)max_len ? peer.payload_left
                                                   : (size_t)max_len;
    memcpy(dst, peer.payload, n);
    peer.payload += n;
    peer.payload_left -= n;
    if (peer.fail_after_read && peer.payload_left == 0) {
        arm(ALWAYS);
    }
    return (int)n;
}

/* ---- The file system under test ---- */

static struct blkdev *disk;
static struct lfs_mount *mnt;
static struct shell_session *session;
static struct shell_io io;

static void teardown(void)
{
    if (bad.dev) {
        bad_detach();
    }
    if (session) {
        shell_session_unbind(task_current());
        session->io = NULL;
        shell_session_free(session);
        session = NULL;
    }
    if (mnt) {
        const char *sub;
        (void)vfs_unmount(vfs_lookup_mount(MNT, &sub));
        (void)littlefs_unmount(mnt);
        mnt = NULL;
    }
    if (disk) {
        ramdisk_destroy(disk);
        disk = NULL;
    }
}

static bool setup(void)
{
    disk = ramdisk_create("test_werr", 4096, 64);
    mnt = disk ? littlefs_mount_at(MNT, disk, true) : NULL;
    session = shell_session_alloc();
    if (!mnt || !session) {
        unity_fail(__FILE__, __LINE__, "setup");
        return false;
    }
    memset(&io, 0, sizeof(io));
    io.write = peer_write;
    io.read_buf = peer_read_buf;
    session->io = &io;
    shell_session_bind(task_current(), session);
    memset(&peer, 0, sizeof(peer));
    bad_attach(disk);
    return true;
}

static int read_file(struct lfs_mount *m, const char *path, char *buf, size_t cap)
{
    int f = littlefs_file_open(m, path, LFS_O_RDONLY);
    if (f < 0) {
        return -1;
    }
    int n = littlefs_file_read(m, f, buf, cap);
    (void)littlefs_file_close(m, f);
    return n;
}

static bool holds(const char *want, size_t len)
{
    static char buf[6000];
    return read_file(mnt, "/f", buf, sizeof(buf)) == (int)len &&
           memcmp(buf, want, len) == 0;
}

static bool all_handles_free(void)
{
    int f[LFS_SLM_MAX_FILES];
    int n = 0;
    while (n < LFS_SLM_MAX_FILES) {
        f[n] = littlefs_file_open(mnt, "/src", LFS_O_RDONLY);
        if (f[n] < 0 && f[n] >= -100) {     /* an error, not a handle */
            break;
        }
        n++;
    }
    for (int i = 0; i < n; i++) {
        (void)littlefs_file_close(mnt, f[i]);
    }
    return n == LFS_SLM_MAX_FILES;
}

struct write_case {
    const char *before;         /* content of /f, NULL = no such file */
    const char *prepare[2];     /* commands that run with a working disk */
    const char *cmd;
    const char *payload;        /* what the peer sends after the command */
    const char *after;
    size_t      after_len;
    const char *claim;          /* printed on success only */
    const char *close_error;    /* printed when the close failed; NULL = the
                                 * close of this command has nothing to write */
};

static char src[5000];          /* more than LittleFS keeps in its cache */

static void sweep(const struct write_case *c)
{
    static char msg[160];
    uint32_t at_close = 0;

    for (uint32_t k = 1; k < MAX_OPS; k++) {
        arm(0);
        (void)littlefs_remove(mnt, "/f");
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, "/src", src, sizeof(src)));
        if (c->before) {
            TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, "/f", c->before,
                                                       strlen(c->before)));
        }
        for (size_t i = 0; i < 2 && c->prepare[i]; i++) {
            TEST_ASSERT_EQUAL_INT(0, shell_execute(c->prepare[i]));
        }
        peer.len = 0;
        peer.out[0] = '\0';
        peer.payload = c->payload;
        peer.payload_left = c->payload ? strlen(c->payload) : 0;

        arm(k);
        const int rc = shell_execute(c->cmd);
        const bool hit = bad.hit;
        arm(0);

        const bool saved = holds(c->after, c->after_len);
        const bool claimed = strstr(peer.out, c->claim) != NULL;
        if (Unity.current_test_failed) {
            return;
        }
        if ((rc == 0) != claimed || (rc == 0 && !saved) || (!hit && rc != 0) ||
            !all_handles_free()) {
            uart_snprintf(msg, sizeof(msg),
                          "`%s`, write %u fails: rc=%d claimed=%d saved=%d",
                          c->cmd, k, rc, claimed, saved);
            unity_fail(__FILE__, __LINE__, msg);
            return;
        }
        if (c->close_error && strstr(peer.out, c->close_error)) {
            at_close++;
        }
        if (!hit) {
            TEST_ASSERT_TRUE(k > 1);
            /* Without a failed close the sweep would prove nothing. */
            TEST_ASSERT_TRUE(!c->close_error || at_close > 0);
            return;
        }
    }
    unity_fail(__FILE__, __LINE__, "the command never ran without an error");
}

#define CLOSE_ERROR "closing the file failed"

static void run_case(const struct write_case *c)
{
    for (size_t i = 0; i < sizeof(src); i++) {
        src[i] = (char)('a' + i % 23);
    }
    if (setup()) {
        sweep(c);
    }
    teardown();
}

static void test_write_reports_failed_close(void)
{
    static const struct write_case c = {
        .before = "old", .cmd = "write " MNT "/f new",
        .after = "new", .after_len = 3, .claim = "Wrote", .close_error = CLOSE_ERROR,
    };
    run_case(&c);
}

static void test_put_reports_failed_close(void)
{
    static const struct write_case c = {
        .before = "old", .cmd = "put " MNT "/f 6e6577",
        .after = "new", .after_len = 3, .claim = "Wrote", .close_error = CLOSE_ERROR,
    };
    static const struct write_case a = {
        .before = "old", .cmd = "put -a " MNT "/f 6e6577",
        .after = "oldnew", .after_len = 6, .claim = "Appended", .close_error = CLOSE_ERROR,
    };
    run_case(&c);
    run_case(&a);
}

static void test_append_reports_failed_close(void)
{
    static const struct write_case c = {
        .before = "old", .cmd = "append " MNT "/f new",
        .after = "oldnew\n", .after_len = 7, .claim = "Appended", .close_error = CLOSE_ERROR,
    };
    run_case(&c);
}

static void test_cp_reports_failed_close(void)
{
    static const struct write_case c = {
        .before = "old", .cmd = "cp " MNT "/src " MNT "/f",
        .after = src, .after_len = sizeof(src), .claim = "Copied", .close_error = CLOSE_ERROR,
    };
    run_case(&c);
}

/* touch writes when it creates the file, in the open; its close has nothing
 * left to write. */
static void test_touch_reports_failed_write(void)
{
    static const struct write_case c = {
        .cmd = "touch " MNT "/f",
        .after = "", .after_len = 0, .claim = "Touched",
    };
    run_case(&c);
}

static void test_truncate_reports_failed_close(void)
{
    static const struct write_case c = {
        .before = "old", .cmd = "truncate " MNT "/f 1",
        .after = "o", .after_len = 1, .claim = "Truncated", .close_error = CLOSE_ERROR,
    };
    run_case(&c);
}

static void test_xput_finish_reports_failed_close(void)
{
    static const struct write_case c = {
        .before = "old",
        .prepare = { "xput begin " MNT "/f 3", "xput chunk 0 6e6577" },
        .cmd = "xput finish",
        .after = "new", .after_len = 3, .claim = "XPUT ok finish", .close_error = CLOSE_ERROR,
    };
    run_case(&c);
}

static void test_xput_bin_reports_failed_close(void)
{
    static const struct write_case c = {
        .cmd = "xput-bin " MNT "/f 3", .payload = "new",
        .after = "new", .after_len = 3, .claim = "XPUT-BIN done",
        .close_error = "XPUT-BIN err received=0 reason=close\r\n",
    };
    run_case(&c);

    /* The peer drops after 3 of 5 bytes and the card refuses them: the error
     * line must not count them as stored. */
    if (setup()) {
        peer.payload = "new";
        peer.payload_left = 3;
        peer.fail_after_read = true;
        TEST_ASSERT_TRUE(shell_execute("xput-bin " MNT "/f 5") != 0);
        arm(0);
        TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN err received=0 reason=closed\r\n"));
        TEST_ASSERT_TRUE(holds("", 0));

        /* With a working card they are stored and counted. */
        peer.payload = "new";
        peer.payload_left = 3;
        peer.fail_after_read = false;
        TEST_ASSERT_TRUE(shell_execute("xput-bin " MNT "/f 5") != 0);
        TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN err received=3 reason=closed\r\n"));
        TEST_ASSERT_TRUE(holds("new", 3));
    }
    teardown();

    /* The card refuses the second block (a block is 128 KB): the first one was
     * taken, but LittleFS drops it with the failed file. */
    static char big[140000];
    if (setup()) {
        peer.payload = big;
        peer.payload_left = sizeof(big);
        peer.fail_after_read = true;
        TEST_ASSERT_TRUE(shell_execute("xput-bin " MNT "/f 140000") != 0);
        arm(0);
        TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN err received=0 reason=write\r\n"));
        TEST_ASSERT_TRUE(holds("", 0));
    }
    teardown();
}

#if defined(NET_SSHD)
/* ---- /mnt/files/etc: its RAM disk is made to fail ---- */

static struct lfs_mount *files_begin(void)
{
    const char *sub;
    struct blkdev *dev = blkdev_find("ramdisk0");
    struct lfs_mount *files = vfs_get_mount_ctx("/mnt/files", &sub);
    if (!dev || !files) {
        unity_fail(__FILE__, __LINE__, "/mnt/files is not the RAM disk");
        return NULL;
    }
    bad_attach(dev);
    return files;
}

static void files_end(struct lfs_mount *files)
{
    bad_detach();
    /* The failed writes would be reported by the next `sync`. */
    (void)littlefs_sync(files, false, 1000);
}

/* A failed save leaves the old file or, when only the last sync of the rename
 * failed, the whole new one. Never an empty or a torn one. */
static void passwd_sweep(struct lfs_mount *files)
{
    /* Well-formed entries: 16 bytes of salt, 32 of hash. */
#define ENTRY(user) user ":$scrypt$N=15,r=8,p=1$AAAAAAAAAAAAAAAAAAAAAA$" \
                    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA:0:/\n"
    static const char users[] = ENTRY("ann") ENTRY("bob");
    static char now[sizeof(users) + 1];
    const int len = (int)sizeof(users) - 1;
    const int len_ann = (int)sizeof(ENTRY("ann")) - 1;
    uint32_t failed = 0;

    (void)littlefs_mkdir(files, "/etc");

    for (uint32_t k = 1; k < MAX_OPS && !Unity.current_test_failed; k++) {
        arm(0);
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(files, "/etc/passwd", users, (size_t)len));
        arm(k);
        const int rc = passwd_deluser("bob");
        const bool hit = bad.hit;
        arm(0);
        const int n = read_file(files, "/etc/passwd", now, sizeof(now));
        if (rc == PASSWD_OK) {
            TEST_ASSERT_EQUAL_INT(len_ann, n);
        } else {
            failed++;
            TEST_ASSERT_EQUAL_INT(PASSWD_E_IO, rc);
            TEST_ASSERT_TRUE(n == len || (n == len_ann && bad.hit_sync));
        }
        TEST_ASSERT_EQUAL_MEMORY(users, now, (size_t)n);
        if (!hit) {
            TEST_ASSERT_EQUAL_INT(PASSWD_OK, rc);
            TEST_ASSERT_TRUE(failed > 0);
            return;
        }
    }
    TEST_ASSERT_TRUE(Unity.current_test_failed);
}

static void test_passwd_failed_save_keeps_users(void)
{
    struct lfs_mount *files = files_begin();
    if (files) {
        passwd_sweep(files);
        arm(0);
        (void)littlefs_remove(files, "/etc/passwd");
        files_end(files);
    }
}

/* A failed regenerate says so and leaves the old key in place, or the whole new
 * one when only the last sync of the rename failed. */
static void host_key_sweep(struct lfs_mount *files)
{
    uint8_t old[HOST_KEY_RAW_BUF_LEN], new[HOST_KEY_RAW_BUF_LEN], now[HOST_KEY_RAW_BUF_LEN];
    struct lfs_entry_info info;
    uint32_t failed = 0, no_pub = 0;

    for (uint32_t k = 1; k < MAX_OPS && !Unity.current_test_failed; k++) {
        arm(0);
        TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(old));
        arm(k);
        const int rc = host_key_regenerate(new);
        const bool hit = bad.hit;
        arm(0);
        TEST_ASSERT_EQUAL_INT(sizeof(now),
                              read_file(files, "/etc/ssh/host_ed25519_key",
                                        (char *)now, sizeof(now)));
        if (rc == HOST_KEY_E_PERSIST) {
            failed++;
            TEST_ASSERT_TRUE(memcmp(old, now, sizeof(now)) == 0 ||
                             (bad.hit_sync && memcmp(new, now, sizeof(now)) == 0));
        } else {
            TEST_ASSERT_EQUAL_MEMORY(new, now, sizeof(now));
            const bool pub = littlefs_stat_path(files, "/etc/ssh/host_ed25519_key.pub",
                                                &info) == 0;
            if (rc == HOST_KEY_E_PUB_FILE) {
                no_pub++;
                TEST_ASSERT_FALSE(pub);
            } else {
                TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, rc);
                TEST_ASSERT_TRUE(pub && info.size > 0);
            }
        }
        if (!hit) {
            TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, rc);
            TEST_ASSERT_TRUE(failed > 0 && no_pub > 0);
            return;
        }
    }
    TEST_ASSERT_TRUE(Unity.current_test_failed);
}

static void test_host_key_failed_save_keeps_old_key(void)
{
    struct lfs_mount *files = files_begin();
    if (files) {
        host_key_sweep(files);
        files_end(files);
    }
}

/* First boot with a card that takes no writes: sshd still gets a key, which is
 * not stored. */
static void test_host_key_unsaved_key_is_usable(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN] = { 0 };
    const uint8_t zero[HOST_KEY_RAW_BUF_LEN] = { 0 };
    struct lfs_entry_info info;
    struct lfs_mount *files = files_begin();
    if (files) {
        (void)littlefs_remove(files, "/etc/ssh/host_ed25519_key");
        arm(ALWAYS);
        const int rc = host_key_load_or_generate(key);
        arm(0);
        TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, rc);
        TEST_ASSERT_TRUE(memcmp(key, zero, sizeof(key)) != 0);
        TEST_ASSERT_TRUE(littlefs_stat_path(files, "/etc/ssh/host_ed25519_key", &info) != 0);
        files_end(files);
    }
}
#endif

int test_suite_fs_write_errors(void)
{
    uart_puts("\n[TEST] Writers report a failed close (#1579)\n");
    UNITY_BEGIN();
    RUN_TEST(test_write_reports_failed_close);
    RUN_TEST(test_put_reports_failed_close);
    RUN_TEST(test_append_reports_failed_close);
    RUN_TEST(test_cp_reports_failed_close);
    RUN_TEST(test_touch_reports_failed_write);
    RUN_TEST(test_truncate_reports_failed_close);
    RUN_TEST(test_xput_finish_reports_failed_close);
    RUN_TEST(test_xput_bin_reports_failed_close);
#if defined(NET_SSHD)
    RUN_TEST(test_passwd_failed_save_keeps_users);
    RUN_TEST(test_host_key_failed_save_keeps_old_key);
    RUN_TEST(test_host_key_unsaved_key_is_usable);
#endif
    return UNITY_END();
}
