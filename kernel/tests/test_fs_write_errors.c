/*
 * test_fs_write_errors.c - writers report a failed close or sync (#1579)
 *
 * LittleFS keeps the end of a file in its cache until the close, so a write the
 * card refuses can show up only there. Each test runs one command again and
 * again on a RAM disk whose 1st, 2nd, 3rd, ... write operation (program, erase
 * or sync) fails, until a run gets by without reaching the failing one. Every
 * run has to end in one of two ways: the command returned 0 and the file holds
 * the new content, or it returned an error and did not claim success.
 *
 * #1609 adds reads: the 1st, 2nd, 3rd, ... read fails during cp, passwd and
 * the host-key load, and a read error must never count as a missing file or
 * the end of one. With NET_SSHD it also checks a power cut at each write of a
 * passwd change (an undo log of the RAM disk, mounted as it was after each
 * write), a kill while passwd has its new file open, and two changes at once.
 *
 * #1703: two sessions run write, append, put or xput at the same time, and each
 * file has to hold its own session's data.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/blkdev.h"
#include "../include/littlefs_slm.h"
#include "../include/littlefs_vfs.h"
#include "../include/lua_slm.h"
#include "../include/ramdisk.h"
#include "../include/sched.h"
#include "../include/shell.h"
#include "../include/shell_io.h"
#include "../include/shell_session.h"
#include "../include/smp.h"
#include "../include/string.h"
#include "../include/task.h"
#include "../include/uart.h"
#include "../include/vfs.h"
#include "test_wait.h"
#if defined(NET_SSHD)
#include "../include/kill_defer.h"
#include "../include/wipe_witness.h"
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
    bool reads;                 /* reads fail and are counted, not writes */
} bad;

static bool op_fails(bool is_sync)
{
    if (bad.reads) {
        return false;
    }
    bad.count++;
    if (bad.fail_at == ALWAYS || bad.count == bad.fail_at) {
        bad.hit = true;
        bad.hit_sync = is_sync;
        return true;
    }
    return false;
}

/* Called before each program or erase that goes through, with the range it
 * changes (the power-cut test records the old bytes there). */
static void (*bad_before_write)(struct blkdev *dev, uint32_t block, uint32_t off,
                                uint32_t size);

static int bad_prog(struct blkdev *dev, uint32_t block, uint32_t off,
                    const void *buf, uint32_t size)
{
    if (op_fails(false)) {
        return BLKDEV_ERR_IO;
    }
    if (bad_before_write) {
        bad_before_write(dev, block, off, size);
    }
    return bad.real->prog(dev, block, off, buf, size);
}

static int bad_erase(struct blkdev *dev, uint32_t block)
{
    if (op_fails(false)) {
        return BLKDEV_ERR_IO;
    }
    if (bad_before_write) {
        bad_before_write(dev, block, 0, dev->block_size);
    }
    return bad.real->erase(dev, block);
}

static int bad_sync(struct blkdev *dev)
{
    return op_fails(true) ? BLKDEV_ERR_IO : bad.real->sync(dev);
}

/* Reads: the card returns an error for one read, as an SD card does for a
 * sector it cannot read now (#1609). */
static int bad_read(struct blkdev *dev, uint32_t block, uint32_t off,
                    void *buf, uint32_t size)
{
    if (bad.reads) {
        bad.count++;
        if (bad.fail_at == ALWAYS || bad.count == bad.fail_at) {
            bad.hit = true;
            return BLKDEV_ERR_IO;
        }
    }
    return bad.real->read(dev, block, off, buf, size);
}

static void arm(uint32_t fail_at)
{
    bad.count = 0;
    bad.hit = false;
    bad.reads = false;
    bad.fail_at = fail_at;
}

static void arm_reads(uint32_t fail_at)
{
    arm(fail_at);
    bad.reads = true;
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
    bad.ops.read = bad_read;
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
    teardown();             /* what a test that failed left behind */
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
    static char buf[160000];
    return read_file(mnt, "/f", buf, sizeof(buf)) == (int)len &&
           memcmp(buf, want, len) == 0;
}

/* Where xput-bin keeps an upload of /f until it is complete. */
#define PART "/f.xput-tmp"

static int size_of(const char *path)
{
    struct lfs_entry_info info;
    const int err = littlefs_stat_path(mnt, path, &info);
    return err < 0 ? err : (int)info.size;
}

static int root_entries(struct lfs_mount *m);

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
    bool        else_before;    /* /f holds `before` or `after`, nothing else */
};

static char src[5000];          /* more than LittleFS keeps in its cache */
static char blob[140000];       /* more than one 128 KB block of xput-bin */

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
        const bool torn = c->else_before && !saved &&
                          !holds(c->before, strlen(c->before));
        /* Only one write fails, so xput-bin can remove its partial copy. */
        const bool part = size_of(PART) >= 0;
        if (Unity.current_test_failed) {
            return;
        }
        if ((rc == 0) != claimed || (rc == 0 && !saved) || (!hit && rc != 0) ||
            torn || part || !all_handles_free()) {
            uart_snprintf(msg, sizeof(msg),
                          "`%s`, write %u fails: rc=%d claimed=%d saved=%d torn=%d part=%d",
                          c->cmd, k, rc, claimed, saved, torn, part);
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
    static const struct write_case over_larger = {
        .before = "an older, longer file",
        .cmd = "xput-bin " MNT "/f 3", .payload = "new",
        .after = "new", .after_len = 3, .claim = "XPUT-BIN done",
        .close_error = "XPUT-BIN err received=0 reason=close\r\n",
        .else_before = true,
    };
    run_case(&c);
    run_case(&over_larger);

    /* The peer drops after 3 of 5 bytes and the card refuses them: the error
     * line must not count them as stored. */
    if (setup()) {
        peer.payload = "new";
        peer.payload_left = 3;
        peer.fail_after_read = true;
        TEST_ASSERT_TRUE(shell_execute("xput-bin " MNT "/f 5") != 0);
        arm(0);
        TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN err received=0 reason=closed\r\n"));
        TEST_ASSERT_TRUE(size_of("/f") < 0);

        /* With a working card they are stored and counted, beside the file. */
        peer.payload = "new";
        peer.payload_left = 3;
        peer.fail_after_read = false;
        TEST_ASSERT_TRUE(shell_execute("xput-bin " MNT "/f 5") != 0);
        TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN err received=3 reason=closed\r\n"));
        TEST_ASSERT_TRUE(size_of("/f") < 0);
        TEST_ASSERT_EQUAL_INT(3, size_of(PART));
    }
    teardown();

    /* The card refuses the second block (a block is 128 KB): the first one was
     * taken, but LittleFS drops it with the failed file. */
    if (setup()) {
        peer.payload = blob;
        peer.payload_left = sizeof(blob);
        peer.fail_after_read = true;
        TEST_ASSERT_TRUE(shell_execute("xput-bin " MNT "/f 140000") != 0);
        arm(0);
        TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN err received=0 reason=write\r\n"));
        TEST_ASSERT_TRUE(size_of("/f") < 0);
    }
    teardown();
}

/* ---- xput-bin and a file that is already there (#1706) ---- */

static uint32_t fnv1a32(const char *data, size_t len)
{
    uint32_t h = 0x811C9DC5u;
    for (size_t i = 0; i < len; i++) {
        h = (h ^ (uint8_t)data[i]) * 0x01000193u;
    }
    return h;
}

/* Run `cmd` with a peer that sends `len` bytes and then closes. */
static int upload(const char *cmd, const char *payload, size_t len)
{
    peer.len = 0;
    peer.out[0] = '\0';
    peer.payload = payload;
    peer.payload_left = len;
    return shell_execute(cmd);
}

/* An upload of the same path with other contents: the file must become what
 * was sent, whatever the size of the old one, and all of it must be asked
 * for. The host tool of before #1706 sends this command too. */
static void test_xput_bin_replaces_other_contents(void)
{
    static const char *const old[] = { "OLD-DATA", "OLD", "OLD-DATA, longer", "" };

    if (setup()) {
        for (size_t i = 0; i < sizeof(old) / sizeof(old[0]); i++) {
            TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, "/f", old[i], strlen(old[i])));
            TEST_ASSERT_EQUAL_INT(0, upload("xput-bin " MNT "/f 8", "new-data", 8));
            TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN ready offset=0\r\n"));
            TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN done size=8\r\n"));
            TEST_ASSERT_TRUE(holds("new-data", 8));
            TEST_ASSERT_EQUAL_INT(1, root_entries(mnt));
        }
        /* To an empty file, and a directory is not replaced. */
        TEST_ASSERT_EQUAL_INT(0, upload("xput-bin " MNT "/f 0", "", 0));
        TEST_ASSERT_TRUE(holds("", 0));
        TEST_ASSERT_EQUAL_INT(0, littlefs_mkdir(mnt, "/d"));
        TEST_ASSERT_TRUE(upload("xput-bin " MNT "/d 3", "new", 3) != 0);
        TEST_ASSERT_NULL(strstr(peer.out, "ready"));
        TEST_ASSERT_EQUAL_INT(2, root_entries(mnt));

        /* A directory with the name of the partial copy is not deleted. */
        TEST_ASSERT_EQUAL_INT(0, littlefs_mkdir(mnt, PART));
        TEST_ASSERT_TRUE(upload("xput-bin " MNT "/f 3", "new", 3) != 0);
        TEST_ASSERT_NULL(strstr(peer.out, "ready"));
        TEST_ASSERT_NOT_NULL(strstr(peer.out, MNT PART ": Is a directory\r\n"));
        TEST_ASSERT_TRUE(holds("", 0));
        TEST_ASSERT_EQUAL_INT(3, root_entries(mnt));
    }
    teardown();
}

static void fill_blob(void)
{
    for (size_t i = 0; i < sizeof(blob); i++) {
        blob[i] = (char)(i * 7u + i / 251u);
    }
}

/* A cut upload goes on where it stopped only if the caller's checksum matches
 * the partial copy; anything else starts at 0. */
static void test_xput_bin_resumes_a_proven_prefix(void)
{
    static const uint32_t cut = 135000;
    const uint32_t len = sizeof(blob);
    char cmd[96];

    fill_blob();
    const uint32_t sum = fnv1a32(blob, cut);
    const struct {
        uint32_t have;
        uint32_t sum;
        uint32_t offset;
    } tries[] = {
        { cut, sum, cut },
        { cut, sum ^ 1u, 0 },                       /* other contents */
        { cut - 1, fnv1a32(blob, cut - 1), 0 },     /* not the size it has */
        { 0, 0x811C9DC5u, 0 },
    };

    if (setup()) {
        for (size_t i = 0; i < sizeof(tries) / sizeof(tries[0]); i++) {
            TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, "/f", "old", 3));
            TEST_ASSERT_TRUE(upload("xput-bin " MNT "/f 140000", blob, cut) != 0);
            TEST_ASSERT_NOT_NULL(strstr(peer.out,
                                        "XPUT-BIN err received=135000 reason=closed\r\n"));
            TEST_ASSERT_TRUE(holds("old", 3));
            TEST_ASSERT_EQUAL_INT((int)cut, size_of(PART));

            uart_snprintf(cmd, sizeof(cmd), "xput-bin " MNT "/f %u %u %u",
                          (unsigned)len, (unsigned)tries[i].have, (unsigned)tries[i].sum);
            const uint32_t from = tries[i].offset;
            TEST_ASSERT_EQUAL_INT(0, upload(cmd, blob + from, len - from));
            uart_snprintf(cmd, sizeof(cmd), "XPUT-BIN ready offset=%u\r\n", (unsigned)from);
            TEST_ASSERT_NOT_NULL(strstr(peer.out, cmd));
            TEST_ASSERT_TRUE(holds(blob, len));
            TEST_ASSERT_EQUAL_INT(1, root_entries(mnt));
        }

        /* All of it arrived before the cut: nothing is left to send. */
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, PART, "new", 3));
        uart_snprintf(cmd, sizeof(cmd), "xput-bin " MNT "/f 3 3 %u",
                      (unsigned)fnv1a32("new", 3));
        TEST_ASSERT_EQUAL_INT(0, upload(cmd, "", 0));
        TEST_ASSERT_TRUE(holds("new", 3));

        /* A partial copy longer than the new file, then bad arguments. */
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, PART, "new-data", 8));
        uart_snprintf(cmd, sizeof(cmd), "xput-bin " MNT "/f 3 8 %u",
                      (unsigned)fnv1a32("new-data", 8));
        TEST_ASSERT_EQUAL_INT(0, upload(cmd, "abc", 3));
        TEST_ASSERT_TRUE(holds("abc", 3));
        TEST_ASSERT_TRUE(upload("xput-bin " MNT "/f 3 2", "new", 3) != 0);
        TEST_ASSERT_TRUE(upload("xput-bin " MNT "/f 3 2 0x1", "new", 3) != 0);
        TEST_ASSERT_TRUE(holds("abc", 3));

        /* A card that cannot read the partial copy proves nothing. */
        TEST_ASSERT_TRUE(upload("xput-bin " MNT "/f 140000", blob, cut) != 0);
        uart_snprintf(cmd, sizeof(cmd), "xput-bin " MNT "/f %u %u %u",
                      (unsigned)len, (unsigned)cut, (unsigned)sum);
        arm_reads(20);
        TEST_ASSERT_EQUAL_INT(0, upload(cmd, blob, len));
        TEST_ASSERT_TRUE(bad.hit);
        arm(0);
        TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN ready offset=0\r\n"));
        TEST_ASSERT_TRUE(holds(blob, len));
    }
    teardown();
}

/* No room for the old and the new file at once: the old one stays, the partial
 * copy gives its blocks back, the rest of the payload is not left for the
 * shell to run as commands, and the next upload works. */
static void test_xput_bin_full_disk_keeps_old_file(void)
{
    fill_blob();
    if (setup()) {
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, "/f", blob, sizeof(blob)));
        TEST_ASSERT_TRUE(upload("xput-bin " MNT "/f 139999", blob + 1, 139999) != 0);
        TEST_ASSERT_NOT_NULL(strstr(peer.out, "XPUT-BIN err received=0 reason=write\r\n"));
        TEST_ASSERT_EQUAL_INT(0, (int)peer.payload_left);
        TEST_ASSERT_TRUE(holds(blob, sizeof(blob)));
        TEST_ASSERT_EQUAL_INT(1, root_entries(mnt));

        TEST_ASSERT_EQUAL_INT(0, upload("xput-bin " MNT "/f 50000", blob + 1, 50000));
        TEST_ASSERT_TRUE(holds(blob + 1, 50000));
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, "/src", "s", 1));
        TEST_ASSERT_TRUE(all_handles_free());
    }
    teardown();
}

/* ---- Reads that fail (#1609) ---- */

/* Names in the root directory, "." and ".." not counted. */
static int root_entries(struct lfs_mount *m)
{
    struct lfs_entry_info info;
    int d = littlefs_dir_open(m, "/");
    if (d < 0) {
        return d;
    }
    int n = 0;
    while (littlefs_dir_read(m, d, &info) > 0) {
        if (strcmp(info.name, ".") != 0 && strcmp(info.name, "..") != 0) {
            n++;
        }
    }
    (void)littlefs_dir_close(m, d);
    return n;
}

/* The 1st, 2nd, 3rd, ... read of the card fails during `cp`. A read error of
 * the source used to end the copy like the end of the file: `Copied N bytes`,
 * 0, and a short destination. Every run must end with the whole copy and the
 * claim, or an error, no claim and the old destination. */
static void cp_read_sweep(void)
{
    static char msg[160];
    uint32_t failed = 0;

    for (uint32_t k = 1; k < MAX_OPS; k++) {
        arm(0);
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, "/src", src, sizeof(src)));
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, "/f", "old", 3));
        peer.len = 0;
        peer.out[0] = '\0';

        arm_reads(k);
        const int rc = shell_execute("cp " MNT "/src " MNT "/f");
        const bool hit = bad.hit;
        arm(0);

        const bool copied = holds(src, sizeof(src));
        const bool old = holds("old", 3);
        const bool claimed = strstr(peer.out, "Copied") != NULL;
        const int names = root_entries(mnt);
        if ((rc == 0) != claimed || (rc == 0 && !copied) || (!copied && !old) ||
            (!hit && rc != 0) || names != 2 || !all_handles_free()) {
            uart_snprintf(msg, sizeof(msg),
                          "cp, read %u fails: rc=%d claimed=%d copied=%d old=%d "
                          "names=%d", k, rc, claimed, copied, old, names);
            uart_printf("  cp said: %s\n", peer.out);
            unity_fail(__FILE__, __LINE__, msg);
            return;
        }
        if (rc != 0) {
            failed++;
        }
        if (!hit) {
            /* Without a failed read after the first byte the sweep proves
             * nothing. */
            TEST_ASSERT_TRUE(failed > 0);
            return;
        }
    }
    unity_fail(__FILE__, __LINE__, "cp never ran without an error");
}

/* Read the open file from its start in 100-byte pieces, so the reads go
 * through LittleFS's caches. Returns the bytes read or the first error. */
static int read_pieces(int f, char *buf, size_t cap)
{
    size_t pos = 0;
    if (littlefs_file_seek(mnt, f, 0, LFS_SEEK_SET) != 0) {
        return -1000;
    }
    while (pos < cap) {
        const size_t want = cap - pos < 100u ? cap - pos : 100u;
        const int n = littlefs_file_read(mnt, f, buf + pos, want);
        if (n < 0) {
            return n;
        }
        if (n == 0) {
            break;
        }
        pos += (size_t)n;
    }
    return (int)pos;
}

/* The 1st, 2nd, 3rd, ... read of the card fails while a file is opened and
 * read; the card then reads again. The same open file read again from its
 * start, and the file opened again, must give the right bytes: LittleFS
 * labelled its cache with the block before the read that failed to fill it
 * (#1609). */
static void reread_sweep(void)
{
    static char got[sizeof(src)], msg[160];
    uint32_t failed = 0;

    for (uint32_t k = 1; k < MAX_OPS; k++) {
        arm(0);
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(mnt, "/src", src, sizeof(src)));
        arm_reads(k);
        const int f = littlefs_file_open(mnt, "/src", LFS_O_RDONLY);
        const int first = f >= 0 ? read_pieces(f, got, sizeof(got)) : f;
        const bool hit = bad.hit;
        arm(0);
        int again = 0;
        bool same_ok = true;
        if (f >= 0) {
            memset(got, 0, sizeof(got));
            again = read_pieces(f, got, sizeof(got));
            same_ok = again == (int)sizeof(src) && memcmp(got, src, sizeof(src)) == 0;
            (void)littlefs_file_close(mnt, f);
        }
        memset(got, 0, sizeof(got));
        const int reopened = read_file(mnt, "/src", got, sizeof(got));
        const bool reopen_ok = reopened == (int)sizeof(src) &&
                               memcmp(got, src, sizeof(src)) == 0;
        if (!same_ok || !reopen_ok) {
            uart_snprintf(msg, sizeof(msg),
                          "read %u fails: open %d, first read %d, again %d (right "
                          "bytes %d), reopened %d (right bytes %d)", k, f, first,
                          again, same_ok, reopened, reopen_ok);
            unity_fail(__FILE__, __LINE__, msg);
            return;
        }
        if (first < 0) {
            failed++;
        }
        if (!hit) {
            TEST_ASSERT_TRUE(failed > 0);
            return;
        }
    }
    unity_fail(__FILE__, __LINE__, "the read never ran without an error");
}

static void test_read_error_then_read_again(void)
{
    for (size_t i = 0; i < sizeof(src); i++) {
        src[i] = (char)('a' + i % 23);
    }
    if (setup()) {
        reread_sweep();
    }
    teardown();
}

static void test_cp_read_error_keeps_destination(void)
{
    for (size_t i = 0; i < sizeof(src); i++) {
        src[i] = (char)('a' + i % 23);
    }
    if (setup()) {
        cp_read_sweep();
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
    /* Cheap hashes: at the real N=2^15 one takes ~10 s under QEMU TCG, and
     * the sweeps below make one per run. Two digits, as 15: a line keeps its
     * length. */
#if defined(ENABLE_BOOT_TESTS)  /* the hooks exist only there */
    passwd_test_log2_n = 10;
#endif
    return files;
}

static void files_end(struct lfs_mount *files)
{
#if defined(ENABLE_BOOT_TESTS)
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N;
#endif
    if (bad.dev) {
        bad_detach();
    }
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

/* ---- /mnt/files/etc: reads that fail, power cuts, kills (#1609) ---- */

#define PW      "/etc/passwd"
#define PW_TMP  "/etc/passwd.tmp"
#define ANN_NEW "ann:$scrypt$N="

/* The line of `user` in a passwd file, with its '\n', or NULL. */
static const char *user_line(const char *buf, int n, const char *user, int *len)
{
    const int ul = (int)strlen(user);
    int i = 0;
    while (i < n) {
        const int s = i;
        while (i < n && buf[i] != '\n') {
            i++;
        }
        if (i < n) {
            i++;
        }
        if (i - s > ul && memcmp(buf + s, user, (size_t)ul) == 0 && buf[s + ul] == ':') {
            *len = i - s;
            return buf + s;
        }
    }
    return NULL;
}

static int line_count(const char *buf, int n)
{
    int lines = 0;
    for (int i = 0; i < n; i++) {
        lines += buf[i] == '\n';
    }
    return lines;
}

/* `now` holds the two users of `base` (ann and bob): bob's line as it was, and
 * a whole line for ann, old or new. */
static bool users_kept(const char *base, int blen, const char *now, int n)
{
    int bl = 0, nl = 0, al = 0;
    const char *bob_base = user_line(base, blen, "bob", &bl);
    const char *bob_now = user_line(now, n, "bob", &nl);
    const char *ann_now = user_line(now, n, "ann", &al);
    return n > 0 && now[n - 1] == '\n' && line_count(now, n) == 2 && bob_base && bob_now &&
           bl == nl && memcmp(bob_base, bob_now, (size_t)bl) == 0 && ann_now &&
           al > (int)sizeof(ANN_NEW) && memcmp(ann_now, ANN_NEW, sizeof(ANN_NEW) - 1) == 0;
}

/* Two users with real hashes, ann (password ann-old) and bob (bob-pw); their
 * file in `base`. */
static int make_users(struct lfs_mount *files, char *base, size_t cap)
{
    arm(0);
    (void)littlefs_remove(files, PW);
    (void)littlefs_remove(files, PW_TMP);
    if (passwd_adduser("ann", "ann-old") != PASSWD_OK ||
        passwd_adduser("bob", "bob-pw") != PASSWD_OK) {
        return -1;
    }
    return read_file(files, PW, base, cap);
}

/* The 1st, 2nd, 3rd, ... read of the card fails during `passwd ann`. A failed
 * read of the file used to count as an empty file: the new file held ann
 * alone, and bob's next login was refused. Every run must end with ann's new
 * password saved and PASSWD_OK, or PASSWD_E_IO and both users kept. */
static void passwd_read_sweep(struct lfs_mount *files)
{
    static char base[1024], now[1024], msg[160];
    const int blen = make_users(files, base, sizeof(base));
    uint32_t failed = 0;
    TEST_ASSERT_TRUE(blen > 0);

    for (uint32_t k = 1; k < MAX_OPS; k++) {
        arm(0);
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(files, PW, base, (size_t)blen));
        arm_reads(k);
        const int rc = passwd_set("ann", "ann-new");
        const bool hit = bad.hit;
        arm(0);
        const int n = read_file(files, PW, now, sizeof(now));
        const bool same = n == blen && memcmp(now, base, (size_t)n) == 0;
        if (!users_kept(base, blen, now, n) || (rc == PASSWD_OK && same) ||
            (rc != PASSWD_OK && (rc != PASSWD_E_IO || !hit))) {
            uart_snprintf(msg, sizeof(msg),
                          "passwd ann, read %u fails: rc=%d, file %d bytes (was %d), "
                          "%d lines, unchanged=%d", k, rc, n, blen,
                          n > 0 ? line_count(now, n) : -1, same);
            unity_fail(__FILE__, __LINE__, msg);
            return;
        }
        if (rc != PASSWD_OK) {
            failed++;
        }
        if (!hit) {
            uart_printf("  passwd ann: %u of %u runs with a failed read ended in "
                        "PASSWD_E_IO, users kept\n", failed, k - 1);
            TEST_ASSERT_TRUE(failed > 0);
            /* Both log in, ann with the new password. */
            TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("bob", "bob-pw"));
            TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("ann", "ann-new"));
            return;
        }
    }
    unity_fail(__FILE__, __LINE__, "passwd never ran without an error");
}

static void test_passwd_read_error_keeps_users(void)
{
    struct lfs_mount *files = files_begin();
    if (files) {
        passwd_read_sweep(files);
        arm(0);
        (void)littlefs_remove(files, PW);
        files_end(files);
    }
}

/* A file larger than passwd.c reads in one piece: a change must not save the
 * part that fit and drop the users after it. */
static void passwd_oversized(struct lfs_mount *files)
{
    static char big[3400], now[3400];
    static const char ann[] = ENTRY("ann");
    static const char bob[] = ENTRY("bob");
    size_t pos = 0;
    memcpy(big, ann, sizeof(ann) - 1);
    pos += sizeof(ann) - 1;
    big[pos++] = '#';
    while (pos < 3000) {
        big[pos++] = 'x';
    }
    big[pos++] = '\n';
    memcpy(big + pos, bob, sizeof(bob) - 1);
    pos += sizeof(bob) - 1;

    TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(files, PW, big, pos));
    const int set = passwd_set("ann", "ann-new");
    const int del = passwd_deluser("bob");
    const int n = read_file(files, PW, now, sizeof(now));
    uart_printf("  passwd on a %u-byte file: set rc=%d, deluser rc=%d, file %d bytes\n",
                (unsigned)pos, set, del, n);
    TEST_ASSERT_TRUE(set != PASSWD_OK);
    TEST_ASSERT_TRUE(del != PASSWD_OK);
    TEST_ASSERT_EQUAL_INT((int)pos, n);
    TEST_ASSERT_EQUAL_MEMORY(big, now, pos);
}

/* A file that passwd.c writes is one it can read back whole: 23 users of 96
 * bytes, and a 24th would make it exactly 2304 bytes, the read buffer. */
static void passwd_full_file_stays_readable(struct lfs_mount *files)
{
    static char list[2400];
    size_t pos = 0;
    for (int i = 0; i < 23; i++) {
        char line[] = ENTRY("u00");
        line[1] = (char)('0' + i / 10);
        line[2] = (char)('0' + i % 10);
        memcpy(list + pos, line, sizeof(line) - 1);
        pos += sizeof(line) - 1;
    }
    TEST_ASSERT_EQUAL_INT(2208, (int)pos);
    TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(files, PW, list, pos));
    const int add = passwd_adduser("cat", "cat-pw");
    const int del = passwd_deluser("u00");
    uart_printf("  passwd at the size limit: adduser rc=%d, then deluser rc=%d\n", add, del);
    TEST_ASSERT_TRUE(add == PASSWD_OK || add == PASSWD_E_FULL);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, del);
}

static void test_passwd_oversized_file_keeps_users(void)
{
    struct lfs_mount *files = files_begin();
    if (files) {
        passwd_oversized(files);
        if (!Unity.current_test_failed) {
            passwd_full_file_stays_readable(files);
        }
        (void)littlefs_remove(files, PW);
        files_end(files);
    }
}

/* The 1st, 2nd, 3rd, ... read of the card fails while sshd loads its key. A
 * failed read used to count as no key: sshd made a new one and replaced the
 * file, so its fingerprint changed. Every run must end with the stored key
 * returned, or an error and the stored key unchanged. */
static void host_key_read_sweep(struct lfs_mount *files)
{
    static char msg[160];
    uint8_t old[HOST_KEY_RAW_BUF_LEN], got[HOST_KEY_RAW_BUF_LEN], now[HOST_KEY_RAW_BUF_LEN];
    uint32_t failed = 0;

    arm(0);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(old));
    for (uint32_t k = 1; k < MAX_OPS; k++) {
        memset(got, 0, sizeof(got));
        arm_reads(k);
        const int rc = host_key_load_or_generate(got);
        const bool hit = bad.hit;
        arm(0);
        const int n = read_file(files, "/etc/ssh/host_ed25519_key", (char *)now, sizeof(now));
        const bool kept = n == (int)sizeof(now) && memcmp(old, now, sizeof(now)) == 0;
        if (!kept || (rc == HOST_KEY_OK && memcmp(got, old, sizeof(old)) != 0) ||
            (rc != HOST_KEY_OK && !hit)) {
            uart_snprintf(msg, sizeof(msg),
                          "host key load, read %u fails: rc=%d, file kept=%d, "
                          "returned the stored key=%d", k, rc, kept,
                          memcmp(got, old, sizeof(old)) == 0);
            unity_fail(__FILE__, __LINE__, msg);
            return;
        }
        if (rc != HOST_KEY_OK) {
            failed++;
        }
        if (!hit) {
            uart_printf("  host key: %u of %u loads with a failed read refused, "
                        "key kept\n", failed, k - 1);
            TEST_ASSERT_TRUE(failed > 0);
            return;
        }
    }
    unity_fail(__FILE__, __LINE__, "the key never loaded without an error");
}

/* A key file of the wrong size is refused, not replaced by a new key. */
static void host_key_wrong_size(struct lfs_mount *files)
{
    uint8_t got[HOST_KEY_RAW_BUF_LEN];
    char now[HOST_KEY_RAW_BUF_LEN];
    TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(files, "/etc/ssh/host_ed25519_key",
                                               "0123456789", 10));
    const int rc = host_key_load_or_generate(got);
    const int n = read_file(files, "/etc/ssh/host_ed25519_key", now, sizeof(now));
    TEST_ASSERT_TRUE(rc != HOST_KEY_OK);
    TEST_ASSERT_EQUAL_INT(10, n);
    TEST_ASSERT_EQUAL_MEMORY("0123456789", now, 10);
}

static void test_host_key_read_error_keeps_key(void)
{
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
    struct lfs_mount *files = files_begin();
    if (files) {
        host_key_read_sweep(files);
        if (!Unity.current_test_failed) {
            host_key_wrong_size(files);
        }
        arm(0);
        /* A valid key again for the suites after this one. */
        (void)host_key_regenerate(key);
        files_end(files);
    }
}

/* ---- Power cut: the card as it was after each write of a change ---- */

#define CUT_MAX_OPS  512u
#define CUT_POOL     (512u * 1024u)

/* An undo log of the card (/mnt/files' RAM disk): the old bytes of each
 * program and erase. The card after the first k of them is the card now with
 * the later ones undone, newest first. */
static struct {
    bool overflow;
    uint32_t n;
    uint32_t used;
    struct { uint32_t block, off, size, at; } op[CUT_MAX_OPS];
    uint8_t pool[CUT_POOL];
    uint32_t upto;
    struct blkdev dev;
    struct blkdev_ops ops;
} cut;

static void cut_record(struct blkdev *dev, uint32_t block, uint32_t off, uint32_t size)
{
    if (cut.n == CUT_MAX_OPS || cut.used + size > CUT_POOL) {
        cut.overflow = true;
        return;
    }
    cut.op[cut.n].block = block;
    cut.op[cut.n].off = off;
    cut.op[cut.n].size = size;
    cut.op[cut.n].at = cut.used;
    (void)bad.real->read(dev, block, off, cut.pool + cut.used, size);
    cut.used += size;
    cut.n++;
}

static int cut_read(struct blkdev *dev, uint32_t block, uint32_t off, void *buf, uint32_t size)
{
    (void)dev;
    const int rc = bad.real->read(bad.dev, block, off, buf, size);
    for (uint32_t i = cut.n; i-- > cut.upto;) {
        const uint32_t lo = off > cut.op[i].off ? off : cut.op[i].off;
        const uint32_t end = cut.op[i].off + cut.op[i].size;
        const uint32_t hi = off + size < end ? off + size : end;
        if (cut.op[i].block == block && lo < hi) {
            memcpy((uint8_t *)buf + (lo - off), cut.pool + cut.op[i].at + (lo - cut.op[i].off),
                   hi - lo);
        }
    }
    return rc;
}

static int cut_prog(struct blkdev *dev, uint32_t block, uint32_t off, const void *buf,
                    uint32_t size)
{
    (void)dev;
    (void)block;
    (void)off;
    (void)buf;
    (void)size;
    return BLKDEV_ERR_IO;      /* the snapshot is only read */
}

static int cut_erase(struct blkdev *dev, uint32_t block)
{
    (void)dev;
    (void)block;
    return BLKDEV_ERR_IO;
}

static int cut_sync(struct blkdev *dev)
{
    (void)dev;
    return BLKDEV_OK;
}

/* `passwd ann` with every write recorded; then the card after each of them is
 * mounted: its /etc/passwd must be the old file or the new one, whole. */
static void passwd_power_cut(struct lfs_mount *files)
{
    static char base[1024], after[1024], now[1024], msg[160];
    struct lfs_entry_info info;
    const int blen = make_users(files, base, sizeof(base));
    TEST_ASSERT_TRUE(blen > 0);

    memset(&cut, 0, sizeof(cut));
    bad_before_write = cut_record;
    const int rc = passwd_set("ann", "ann-new");
    bad_before_write = NULL;
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, rc);
    TEST_ASSERT_FALSE(cut.overflow);
    const int alen = read_file(files, PW, after, sizeof(after));
    TEST_ASSERT_TRUE(users_kept(base, blen, after, alen));

    cut.dev = *bad.dev;
    cut.ops = *bad.real;
    cut.ops.read = cut_read;
    cut.ops.prog = cut_prog;
    cut.ops.erase = cut_erase;
    cut.ops.sync = cut_sync;
    cut.dev.ops = &cut.ops;
    uint32_t olds = 0, news = 0, tmps = 0;
    for (cut.upto = 0; cut.upto <= cut.n; cut.upto++) {
        struct lfs_mount *m = littlefs_mount(&cut.dev, false);
        int n = -1;
        bool tmp = false;
        if (m) {
            n = read_file(m, PW, now, sizeof(now));
            tmp = littlefs_stat_path(m, PW_TMP, &info) == 0;
            (void)littlefs_unmount(m);
        }
        const bool old = n == blen && memcmp(now, base, (size_t)n) == 0;
        const bool new = n == alen && memcmp(now, after, (size_t)n) == 0;
        if (!old && !new) {
            uart_snprintf(msg, sizeof(msg),
                          "power cut after write %u of %u: mounted=%d, /etc/passwd "
                          "%d bytes, neither the old nor the new file",
                          cut.upto, cut.n, m != NULL, n);
            unity_fail(__FILE__, __LINE__, msg);
            return;
        }
        olds += old;
        news += new;
        tmps += tmp;
    }
    uart_printf("  power cut at each of %u writes of `passwd ann`: old file %u times, "
                "new file %u times, a /etc/passwd.tmp left %u times\n",
                cut.n, olds, news, tmps);
    TEST_ASSERT_TRUE(olds > 0 && news > 0);

    /* A /etc/passwd.tmp left by a cut is overwritten by the next change. */
    TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(files, PW_TMP, "torn", 4));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_deluser("bob"));
    TEST_ASSERT_TRUE(littlefs_stat_path(files, PW_TMP, &info) != 0);
    int al = 0;
    const int n = read_file(files, PW, now, sizeof(now));
    TEST_ASSERT_EQUAL_INT(1, line_count(now, n));
    TEST_ASSERT_NOT_NULL(user_line(now, n, "ann", &al));
}

static void test_passwd_power_cut_old_or_new(void)
{
    struct lfs_mount *files = files_begin();
    if (files) {
        passwd_power_cut(files);
        bad_before_write = NULL;
        arm(0);
        (void)littlefs_remove(files, PW);
        files_end(files);
    }
}

/* ---- A line the store cannot read (#1400 review round 4, C7) ---- */

/* A change is made of the lines that parse. With a line that does not, the
 * new file used to be written without it: that user was gone for good.
 * Every change is refused instead and the file stays byte for byte. */
static void passwd_unreadable_line(struct lfs_mount *files)
{
    static char base[1024], with[1024], now[1024];
    static const char odd[] = "carl:$scrypt$N=15,r=8,p=1,x=1$c2FsdA$aGFzaA:0:/\n";
    const int blen = make_users(files, base, sizeof(base));
    TEST_ASSERT_TRUE(blen > 0);
    TEST_ASSERT_TRUE((size_t)blen + sizeof(odd) < sizeof(with));

    /* ann, the line that does not parse, bob. */
    int al = 0;
    const char *ann = user_line(base, blen, "ann", &al);
    TEST_ASSERT_NOT_NULL(ann);
    /* `al` counts the line's '\n'. */
    TEST_ASSERT_TRUE(ann == base && al < blen && base[al - 1] == '\n');
    size_t pos = 0;
    memcpy(with, base, (size_t)al);
    pos += (size_t)al;
    memcpy(with + pos, odd, sizeof(odd) - 1);
    pos += sizeof(odd) - 1;
    memcpy(with + pos, base + al, (size_t)(blen - al));
    pos += (size_t)(blen - al);
    TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(files, PW, with, pos));

    const int set = passwd_set("ann", "ann-new");
    const int add = passwd_adduser("dora", "dora-pw");
    const int del = passwd_deluser("bob");
    const int n = read_file(files, PW, now, sizeof(now));
    uart_printf("  passwd with an unreadable line: set rc=%d, adduser rc=%d, "
                "deluser rc=%d, file %d bytes (was %u)\n", set, add, del, n,
                (unsigned)pos);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_FORMAT, set);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_FORMAT, add);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_FORMAT, del);
    TEST_ASSERT_EQUAL_INT((int)pos, n);
    TEST_ASSERT_EQUAL_MEMORY(with, now, pos);
    /* The users whose lines parse still log in. */
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("ann", "ann-old"));
}

/* The store never writes a line it cannot read back: a name that would
 * make one ("a:b" is cut at the ':', "#x" is a comment, a control byte)
 * is refused by adduser and passwd before anything is written, so a
 * mistyped name cannot leave the unreadable line that stops every later
 * change. A name the rule allows is written and read back. */
static void passwd_unstorable_names(struct lfs_mount *files)
{
    static char base[1024], now[1024];
    static const char *const odd_names[] = {
        "", "a:b", ":", "#late", "tab\tname", "new\nline", "del\x7f",
    };
    static const char *const good[] = { "a#b", "dot.name-1_x", "sp ace" };
    const int blen = make_users(files, base, sizeof(base));
    TEST_ASSERT_TRUE(blen > 0);

    const size_t n_odd = sizeof(odd_names) / sizeof(odd_names[0]);
    for (size_t i = 0; i < n_odd; i++) {
        TEST_ASSERT_TRUE_MESSAGE(passwd_adduser(odd_names[i], "pw") == PASSWD_E_BAD_ARG,
                                 "adduser took a name the store cannot read back");
        TEST_ASSERT_TRUE_MESSAGE(passwd_set(odd_names[i], "pw") == PASSWD_E_BAD_ARG,
                                 "passwd took a name the store cannot read back");
    }
    int n = read_file(files, PW, now, sizeof(now));
    TEST_ASSERT_EQUAL_INT(blen, n);
    TEST_ASSERT_EQUAL_MEMORY(base, now, (size_t)blen);

    /* Every name the store does take is one it reads back, and the
     * store still changes afterwards. */
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        TEST_ASSERT_TRUE_MESSAGE(passwd_adduser(good[i], "good-pw") == PASSWD_OK,
                                 "adduser refused a name the rule allows");
        TEST_ASSERT_TRUE_MESSAGE(passwd_verify(good[i], "good-pw") == PASSWD_OK,
                                 "a line the store wrote was not read back");
    }
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        TEST_ASSERT_TRUE_MESSAGE(passwd_deluser(good[i]) == PASSWD_OK,
                                 "the store stopped taking changes");
    }
    n = read_file(files, PW, now, sizeof(now));
    uart_printf("  passwd names: %u refused, %u written and read back, file "
                "%d bytes again (was %d)\n",
                (unsigned)n_odd,
                (unsigned)(sizeof(good) / sizeof(good[0])), n, blen);
    TEST_ASSERT_EQUAL_INT(2, line_count(now, n));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("ann", "ann-old"));
}

/* The LittleFS store took a cost number with a leading zero ("N=015")
 * before #1400, so it still does: that user logs in, and a change by
 * another user keeps the line (rewritten in the one spelling). */
static void passwd_old_cost_spelling(struct lfs_mount *files)
{
    static char base[1024], old[1024], now[1024];
    static const char key[] = "$scrypt$N=";
    const int blen = make_users(files, base, sizeof(base));
    TEST_ASSERT_TRUE(blen > 0 && (size_t)blen + 2u < sizeof(old));

    /* ann's line is the first: "N=15" becomes "N=015". */
    const char *at = strstr(base, key);
    TEST_ASSERT_NOT_NULL(at);
    const size_t num = (size_t)(at - base) + sizeof(key) - 1;
    TEST_ASSERT_TRUE(memcmp(base, "ann:", 4) == 0 && num < 32u);
    memcpy(old, base, num);
    old[num] = '0';
    memcpy(old + num + 1, base + num, (size_t)blen - num);
    TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(files, PW, old, (size_t)blen + 1u));

    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("ann", "ann-old"));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_deluser("bob"));
    const int n = read_file(files, PW, now, sizeof(now));
    int al = 0;
    const char *ann = user_line(now, n, "ann", &al);
    uart_printf("  passwd with \"N=015\": file %d bytes after deluser bob\n", n);
    TEST_ASSERT_EQUAL_INT(1, line_count(now, n));
    TEST_ASSERT_NOT_NULL(ann);
    /* Written back in the one spelling: ann's line as adduser made it. */
    TEST_ASSERT_EQUAL_INT(al, (int)(strchr(base, '\n') - base) + 1);
    TEST_ASSERT_EQUAL_MEMORY(base, ann, (size_t)al);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("ann", "ann-old"));
}

static void test_passwd_unreadable_line_refuses_change(void)
{
    struct lfs_mount *files = files_begin();
    if (files) {
        bad_detach();
        passwd_unreadable_line(files);
        if (!Unity.current_test_failed) {
            passwd_old_cost_spelling(files);
        }
        if (!Unity.current_test_failed) {
            passwd_unstorable_names(files);
        }
        (void)littlefs_remove(files, PW);
        files_end(files);
    }
}

#if defined(ENABLE_BOOT_TESTS)  /* the hooks exist only there */
/* ---- Kill and a second change while `passwd` writes its file ---- */

static struct {
    volatile bool in_hook;      /* the first change waits in the hook */
    volatile bool release;
    bool used;
} tmp_pause;

struct change {
    const char *user, *pw;
    volatile bool done;
    volatile int rc;
    struct task *task;
    uint32_t generation;
};

/* The first change to open /etc/passwd.tmp waits there until it is released,
 * a kill is pending for it, or 10 s passed. */
static void pause_hook(void)
{
    if (tmp_pause.used) {
        return;
    }
    tmp_pause.used = true;
    tmp_pause.in_hook = true;
    for (int i = 0; i < 10000 && !tmp_pause.release && !kill_defer_requested(); i++) {
        task_sleep_ms(1);
    }
    tmp_pause.in_hook = false;
}

static void change_entry(void *arg)
{
    struct change *c = arg;
    c->rc = passwd_set(c->user, c->pw);
    c->done = true;
}

static bool start_change(struct change *c)
{
    c->done = false;
    c->rc = -99;
    c->task = task_create("passwd_chg", change_entry, c);
    if (!c->task) {
        return false;
    }
    c->generation = c->task->generation;
    task_set_affinity(c->task, cpu_count > 1u ? 1u : 0u);
    scheduler_add_task(c->task);
    return true;
}

static bool paused(void *ctx)
{
    (void)ctx;
    return tmp_pause.in_hook;
}

static bool change_gone(void *ctx)
{
    const struct change *c = ctx;
    return c->done || c->task->generation != c->generation;
}

/* Done, or waiting for the passwd lock. */
static bool change_done_or_waiting(void *ctx)
{
    const struct change *c = ctx;
    return c->done || (c->task->generation == c->generation &&
                       c->task->state == TASK_BLOCKED &&
                       c->task->wait_kind == TASK_WAIT_PI_MUTEX);
}

/* All of /mnt/files' file handles can be opened: none was left open. */
static bool files_handles_free(struct lfs_mount *files)
{
    int f[LFS_SLM_MAX_FILES];
    int n = 0;
    while (n < LFS_SLM_MAX_FILES) {
        f[n] = littlefs_file_open(files, PW, LFS_O_RDONLY);
        if (f[n] < 0 && f[n] >= -100) {
            break;
        }
        n++;
    }
    for (int i = 0; i < n; i++) {
        (void)littlefs_file_close(files, f[i]);
    }
    return n == LFS_SLM_MAX_FILES;
}

/* `kill` of a task in `passwd` while the new file is open: the change ends
 * first (no file handle or lock left behind, no .tmp file), then the task. */
static void passwd_kill(struct lfs_mount *files)
{
    static char base[1024], now[1024];
    static struct change c = { .user = "ann", .pw = "ann-killed" };
    struct lfs_entry_info info;
    TEST_ASSERT_TRUE(make_users(files, base, sizeof(base)) > 0);

    /* The same change, not killed: the number of stack areas it wipes
     * (wipe_witness.h). The killed one below must wipe as many: with the
     * kill pending, kill_defer_exit() ends the task inside passwd.c, and
     * a wipe left to the caller (the entry with the new salt and hash)
     * never ran (#1400 review round 4, C8). */
    const uint32_t w0 = wipe_witness_calls();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_set("ann", "ann-ref"));
    const uint32_t wipes_whole = wipe_witness_calls() - w0;
    const int blen = read_file(files, PW, base, sizeof(base));
    TEST_ASSERT_TRUE(blen > 0);
    const uint32_t dirty = wipe_witness_dirty();

    memset((void *)&tmp_pause, 0, sizeof(tmp_pause));
    passwd_test_tmp_open_hook = pause_hook;
    const uint32_t w1 = wipe_witness_calls();
    TEST_ASSERT_TRUE(start_change(&c));
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("passwd in the hook", paused, NULL,
                                             TEST_WAIT_S(60)) >= 0,
                             "passwd did not reach the new file");
    const int krc = task_kill_deferring(c.task, c.generation);
    TEST_ASSERT_TRUE(test_wait_until("killed passwd gone", change_gone, &c,
                                     TEST_WAIT_S(10)) >= 0);
    passwd_test_tmp_open_hook = NULL;
    const uint32_t wipes_killed = wipe_witness_calls() - w1;

    const int n = read_file(files, PW, now, sizeof(now));
    const bool handles = files_handles_free(files);
    const bool tmp = littlefs_stat_path(files, PW_TMP, &info) == 0;
    uart_printf("  kill in passwd: kill rc=%d, passwd returned=%d, file %d bytes, "
                "handles free=%d, .tmp left=%d, stack areas wiped %u (a whole "
                "change: %u)\n", krc, c.done, n, handles, tmp,
                (unsigned)wipes_killed, (unsigned)wipes_whole);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, krc);
    TEST_ASSERT_FALSE_MESSAGE(c.done, "the killed passwd returned to its caller");
    TEST_ASSERT_TRUE_MESSAGE(wipes_killed == wipes_whole,
                             "the killed passwd left a stack copy unwiped");
    TEST_ASSERT_EQUAL_UINT32(dirty, wipe_witness_dirty());
    TEST_ASSERT_TRUE(users_kept(base, blen, now, n));
    TEST_ASSERT_TRUE_MESSAGE(handles, "the killed passwd left a file handle open");
    TEST_ASSERT_FALSE_MESSAGE(tmp, "the killed passwd left /etc/passwd.tmp");
    /* The next change runs: no lock was left held. */
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_deluser("bob"));
}

/* Two changes at once (two shells): both are saved. */
static void passwd_two_at_once(struct lfs_mount *files)
{
    static char base[1024], now[1024];
    static struct change a = { .user = "ann", .pw = "ann-a" };
    static struct change b = { .user = "bob", .pw = "bob-b" };
    const int blen = make_users(files, base, sizeof(base));
    TEST_ASSERT_TRUE(blen > 0);

    memset((void *)&tmp_pause, 0, sizeof(tmp_pause));
    passwd_test_tmp_open_hook = pause_hook;
    TEST_ASSERT_TRUE(start_change(&a));
    TEST_ASSERT_TRUE(test_wait_until("first passwd in the hook", paused, NULL,
                                     TEST_WAIT_S(60)) >= 0);
    TEST_ASSERT_TRUE(start_change(&b));
    TEST_ASSERT_TRUE(test_wait_until("second passwd done or waiting",
                                     change_done_or_waiting, &b, TEST_WAIT_S(60)) >= 0);
    tmp_pause.release = true;
    TEST_ASSERT_TRUE(test_wait_until("first passwd done", change_gone, &a,
                                     TEST_WAIT_S(10)) >= 0);
    TEST_ASSERT_TRUE(test_wait_until("second passwd done", change_gone, &b,
                                     TEST_WAIT_S(60)) >= 0);
    passwd_test_tmp_open_hook = NULL;

    const int n = read_file(files, PW, now, sizeof(now));
    uart_printf("  two passwd at once: rc %d and %d, file %d bytes\n", a.rc, b.rc, n);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, a.rc);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, b.rc);
    TEST_ASSERT_EQUAL_INT(2, line_count(now, n));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("ann", "ann-a"));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("bob", "bob-b"));
}

static void test_passwd_kill_during_change(void)
{
    struct lfs_mount *files = files_begin();
    if (files) {
        /* Not through the failing card: this run needs none. */
        bad_detach();
        passwd_kill(files);
        passwd_test_tmp_open_hook = NULL;
        tmp_pause.release = true;
        (void)littlefs_remove(files, PW);
        files_end(files);
    }
}

static void test_passwd_two_changes_at_once(void)
{
    struct lfs_mount *files = files_begin();
    if (files) {
        bad_detach();
        passwd_two_at_once(files);
        passwd_test_tmp_open_hook = NULL;
        tmp_pause.release = true;
        (void)littlefs_remove(files, PW);
        files_end(files);
    }
}
#endif /* ENABLE_BOOT_TESTS */
#endif /* NET_SSHD */

/* ---- Two sessions in the same command at once (#1703) ---- */

/* A session of its own in a task of its own, as two telnet clients have. */
struct writer {
    struct shell_io io;         /* first: writer_out() casts back */
    char out[512];
    size_t len;
    struct shell_session *session;
    struct task *task;
    uint32_t generation;
    const char *cmd;
    volatile int rc;
    volatile bool done;
};

/* Holds the mount: its first card write waits in the block device, with the
 * mount lock taken, until both writers are blocked on that lock. */
static struct {
    struct task *task;
    volatile bool holding;
    volatile bool release;
    volatile bool done;
} holder;

static void hold_mount(struct blkdev *dev, uint32_t block, uint32_t off,
                       uint32_t size)
{
    (void)dev;
    (void)block;
    (void)off;
    (void)size;
    if (task_current() != holder.task || holder.holding) {
        return;
    }
    holder.holding = true;
    for (int i = 0; i < 60000 && !holder.release; i++) {
        task_sleep_ms(1);
    }
}

static void holder_entry(void *arg)
{
    (void)arg;
    (void)littlefs_remove(mnt, "/hold");    /* an unchanged file is not written */
    (void)littlefs_put_file(mnt, "/hold", "h", 1);
    holder.done = true;
}

static void writer_out(struct shell_io *wio, const char *buf, size_t len)
{
    struct writer *w = (struct writer *)wio;
    for (size_t i = 0; i < len && w->len + 1 < sizeof(w->out); i++) {
        w->out[w->len++] = buf[i];
    }
    w->out[w->len] = '\0';
}

static void writer_entry(void *arg)
{
    struct writer *w = arg;
    w->rc = shell_execute(w->cmd);
    shell_session_unbind(task_current());
    w->done = true;
}

static bool writer_start(struct writer *w, const char *cmd, uint32_t cpu)
{
    w->cmd = cmd;
    w->rc = -99;
    w->done = false;
    w->len = 0;
    w->out[0] = '\0';
    w->task = task_create("writer", writer_entry, w);
    if (!w->task) {
        w->done = true;
        return false;
    }
    w->generation = w->task->generation;
    shell_session_bind(w->task, w->session);
    task_set_affinity(w->task, cpu < cpu_count ? cpu : 0u);
    scheduler_add_task(w->task);
    return true;
}

static bool writer_blocked(void *ctx)
{
    const struct writer *w = ctx;
    return !w->done && w->task->generation == w->generation &&
           w->task->state == TASK_BLOCKED &&
           w->task->wait_kind == TASK_WAIT_PI_MUTEX;
}

static bool all_done(void *ctx)
{
    const struct writer *w = ctx;
    return w[0].done && w[1].done && holder.done;
}

/* Runs cmd[0] and cmd[1] at once, and is true when both were blocked on the
 * mount lock together: each has filled its buffer and none has written it. */
static bool run_both(struct writer *w, const char *const cmd[2])
{
    memset((void *)&holder, 0, sizeof(holder));
    w[0].done = w[1].done = true;
    holder.task = task_create("holder", holder_entry, NULL);
    if (!holder.task) {
        return false;
    }
    bad_before_write = hold_mount;
    scheduler_add_task(holder.task);
    bool ok = test_wait_flag("the mount is held", &holder.holding,
                             TEST_WAIT_S(10)) >= 0;
    ok = ok && writer_start(&w[0], cmd[0], 1) &&
         test_wait_until("writer A blocked", writer_blocked, &w[0],
                         TEST_WAIT_S(10)) >= 0;
    ok = ok && writer_start(&w[1], cmd[1], 2) &&
         test_wait_until("writer B blocked", writer_blocked, &w[1],
                         TEST_WAIT_S(10)) >= 0;
    ok = ok && writer_blocked(&w[0]);
    holder.release = true;
    ok = test_wait_until("both commands done", all_done, w,
                         TEST_WAIT_S(60)) >= 0 && ok;
    bad_before_write = NULL;
    return ok;
}

/* One session alone runs `cmd`: the steps before and after the overlap. */
static int run_alone(struct writer *w, const char *cmd)
{
    if (!writer_start(w, cmd, 1)) {
        return -98;
    }
    return test_wait_flag("one command", &w->done, TEST_WAIT_S(60)) >= 0
               ? w->rc : -97;
}

static bool printed_checksum_of(const struct writer *w, char byte, size_t len)
{
    char want[40];
    uint32_t sum = 0x811C9DC5u;
    for (size_t i = 0; i < len; i++) {
        sum = (sum ^ (uint8_t)byte) * 0x01000193u;
    }
    uart_snprintf(want, sizeof(want), "checksum=%lu", (unsigned long)sum);
    return strstr(w->out, want) != NULL;
}

static const char *const pair_path[2] = { "/a", "/b" };

struct pair_case {
    const char *verb[2];        /* what the two sessions run, up to the data */
    char byte[2];               /* the data is 'a' or 'b' PAIR_DATA times; the
                                 * files have to hold these bytes ... */
    size_t len;                 /* ... this often */
    const char *tail;           /* and then this */
    bool xput;                  /* begin before it, finish after it */
};

#define PAIR_DATA 2000u

static void pair_check(struct writer *w, const struct pair_case *c)
{
    static char line[2][PAIR_DATA + 64];
    static char want[PAIR_DATA + 8], got[PAIR_DATA + 8];
    const char *const cmd[2] = { line[0], line[1] };
    const size_t len = c->len + strlen(c->tail);
    char msg[120];

    for (int i = 0; i < 2; i++) {
        const size_t n = strlen(c->verb[i]);
        memcpy(line[i], c->verb[i], n);
        memset(line[i] + n, 'a' + i, PAIR_DATA);
        line[i][n + PAIR_DATA] = '\0';
        if (c->xput) {
            uart_snprintf(msg, sizeof(msg), "xput begin " MNT "%s %u",
                          pair_path[i], (unsigned)c->len);
            TEST_ASSERT_EQUAL_INT(0, run_alone(&w[i], msg));
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(run_both(w, cmd), "the two commands did not overlap");
    TEST_ASSERT_EQUAL_INT(0, w[0].rc);
    TEST_ASSERT_EQUAL_INT(0, w[1].rc);

    bool sums = true;
    for (int i = 0; i < 2 && c->xput; i++) {
        TEST_ASSERT_EQUAL_INT(0, run_alone(&w[i], "xput finish"));
        sums = sums && printed_checksum_of(&w[i], c->byte[i], c->len);
    }
    for (int i = 0; i < 2; i++) {
        memset(want, c->byte[i], c->len);
        memcpy(want + c->len, c->tail, strlen(c->tail));
        const int n = read_file(mnt, pair_path[i], got, sizeof(got));
        if (n != (int)len || memcmp(got, want, len) != 0) {
            uart_snprintf(msg, sizeof(msg),
                          "%s: %d bytes (want %u), first byte 0x%x, want 0x%x",
                          pair_path[i], n, (unsigned)len,
                          (unsigned)(uint8_t)got[0],
                          (unsigned)(uint8_t)want[0]);
            unity_fail(__FILE__, __LINE__, msg);
            return;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(sums, "xput finish printed another checksum");
}

/* `xput resume` reads the file block by block and sums each block after the
 * read. The two sessions start together and then take turns at the mount lock
 * for RESUME_BLOCKS blocks, so one reads while the other sums. Which of the two
 * is faster on a block is not under the test's control: one round missed the
 * fault 2 times in 10, hence several. */
#define RESUME_BLOCKS 20u
#define RESUME_ROUNDS 8

static void resume_check(struct writer *w, const struct pair_case *c)
{
    static char block[4096];
    const size_t size = RESUME_BLOCKS * sizeof(block);

    for (int i = 0; i < 2; i++) {
        memset(block, c->byte[i], sizeof(block));
        const int f = littlefs_file_open(mnt, pair_path[i],
                                         LFS_O_WRONLY | LFS_O_CREAT);
        int bytes = 0;
        for (uint32_t b = 0; b < RESUME_BLOCKS; b++) {
            bytes += littlefs_file_write(mnt, f, block, sizeof(block));
        }
        TEST_ASSERT_EQUAL_INT(0, littlefs_file_close(mnt, f));
        TEST_ASSERT_EQUAL_INT((int)size, bytes);
    }
    for (int round = 0; round < RESUME_ROUNDS; round++) {
        TEST_ASSERT_TRUE_MESSAGE(run_both(w, c->verb),
                                 "the two commands did not overlap");
        for (int i = 0; i < 2; i++) {
            TEST_ASSERT_EQUAL_INT(0, w[i].rc);
            TEST_ASSERT_TRUE_MESSAGE(printed_checksum_of(&w[i], c->byte[i], size),
                                     "xput resume printed another checksum");
        }
    }
}

/* The buffers are on the task's stack, so the deepest way to them has to fit:
 * `put` run by a Lua script, with a command line buffer at each level. Measured
 * in the block device, below all of the file system code. */
static uint32_t deepest;

static void note_depth(struct blkdev *dev, uint32_t block, uint32_t off,
                       uint32_t size)
{
    (void)dev;
    (void)block;
    (void)off;
    (void)size;
    const uintptr_t here = (uintptr_t)__builtin_frame_address(0);
    const uint32_t used = (uint32_t)((uintptr_t)task_current()->stack_top - here);
    deepest = used > deepest ? used : deepest;
}

static void stack_check(struct writer *w, const struct pair_case *c)
{
    /* A filtered run can get here before the shell task registered them. */
    extern shell_cmd_t external_commands[];
    extern int num_external_commands;
    bool have_lua = false;
    for (int i = 0; i < num_external_commands; i++) {
        have_lua |= strcmp(external_commands[i].name, "lua-admin") == 0;
    }
    if (!have_lua) {
        lua_shell_init();
    }
    deepest = 0;
    bad_before_write = note_depth;
    const int rc = run_alone(&w[0], c->verb[0]);
    bad_before_write = NULL;
    uart_printf("  put from Lua: %u of %u stack bytes used at the card write\n",
                deepest, (uint32_t)STACK_SIZE);
    TEST_ASSERT_TRUE_MESSAGE(rc == 0, w[0].out);
    TEST_ASSERT_TRUE(holds("\xaa\xbb", 2));
    TEST_ASSERT_TRUE_MESSAGE(deepest > 0 && deepest < STACK_SIZE / 2,
                             "put leaves less than half of the stack free");
}

static void run_pair(const struct pair_case *c,
                     void (*check)(struct writer *, const struct pair_case *))
{
    static struct writer w[2];
    if (setup()) {
        memset(w, 0, sizeof(w));
        for (int i = 0; i < 2; i++) {
            w[i].io.write = writer_out;
            w[i].session = shell_session_alloc();
            if (w[i].session) {
                w[i].session->io = &w[i].io;
            }
        }
        if (w[0].session && w[1].session) {
            check(w, c);
        } else {
            unity_fail(__FILE__, __LINE__, "no shell session");
        }
        shell_session_free(w[0].session);
        shell_session_free(w[1].session);
    }
    teardown();
}

static void test_two_sessions_write(void)
{
    static const struct pair_case c = {
        .verb = { "write " MNT "/a ", "write " MNT "/b " },
        .byte = { 'a', 'b' }, .len = PAIR_DATA, .tail = "",
    };
    run_pair(&c, pair_check);
}

static void test_two_sessions_append(void)
{
    static const struct pair_case c = {
        .verb = { "append " MNT "/a ", "append " MNT "/b " },
        .byte = { 'a', 'b' }, .len = PAIR_DATA, .tail = "\n",
    };
    run_pair(&c, pair_check);
}

static void test_two_sessions_put(void)
{
    static const struct pair_case c = {
        .verb = { "put " MNT "/a ", "put " MNT "/b " },
        .byte = { (char)0xaa, (char)0xbb }, .len = PAIR_DATA / 2, .tail = "",
    };
    run_pair(&c, pair_check);
}

static void test_two_sessions_xput_chunk(void)
{
    static const struct pair_case c = {
        .verb = { "xput chunk 0 ", "xput chunk 0 " },
        .byte = { (char)0xaa, (char)0xbb }, .len = PAIR_DATA / 2, .tail = "",
        .xput = true,
    };
    run_pair(&c, pair_check);
}

static void test_two_sessions_xput_resume(void)
{
    static const struct pair_case c = {
        .verb = { "xput resume " MNT "/a 90000", "xput resume " MNT "/b 90000" },
        .byte = { 'a', 'b' },
    };
    run_pair(&c, resume_check);
}

static void test_put_from_lua_fits_the_stack(void)
{
    static const struct pair_case c = {
        .verb = { "lua-admin -e \"slm.shell_exec('put " MNT "/f aabb')\"", NULL },
    };
    run_pair(&c, stack_check);
}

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
    RUN_TEST(test_xput_bin_replaces_other_contents);
    RUN_TEST(test_xput_bin_resumes_a_proven_prefix);
    RUN_TEST(test_xput_bin_full_disk_keeps_old_file);
    RUN_TEST(test_read_error_then_read_again);
    RUN_TEST(test_cp_read_error_keeps_destination);
    RUN_TEST(test_two_sessions_write);
    RUN_TEST(test_two_sessions_append);
    RUN_TEST(test_two_sessions_put);
    RUN_TEST(test_two_sessions_xput_chunk);
    RUN_TEST(test_two_sessions_xput_resume);
    RUN_TEST(test_put_from_lua_fits_the_stack);
#if defined(NET_SSHD)
    RUN_TEST(test_passwd_failed_save_keeps_users);
    RUN_TEST(test_host_key_failed_save_keeps_old_key);
    RUN_TEST(test_host_key_unsaved_key_is_usable);
    RUN_TEST(test_passwd_read_error_keeps_users);
    RUN_TEST(test_passwd_oversized_file_keeps_users);
    RUN_TEST(test_passwd_unreadable_line_refuses_change);
    RUN_TEST(test_host_key_read_error_keeps_key);
    RUN_TEST(test_passwd_power_cut_old_or_new);
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_passwd_kill_during_change);
    RUN_TEST(test_passwd_two_changes_at_once);
#endif
#endif
    return UNITY_END();
}
