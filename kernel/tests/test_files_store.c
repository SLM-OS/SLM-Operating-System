/*
 * test_files_store.c - the /mnt/files store on the SD card (#1551)
 *
 * The "card" is a RAM disk behind a small model of an SD card:
 *
 *  - power cut: after `cut_after` more sector writes, the next write or sync
 *    is the moment of the cut, and nothing after it has an effect. A card may
 *    finish buffered writes in any order, so sectors written since the last
 *    sync can be lost at the cut: a pseudo-random part of them, or, with
 *    `newest_only`, all but the one written last. The sweeps run each cut
 *    point both ways, so a missing or misplaced sync shows up.
 *  - I/O errors on reads or writes of a sector range, and on syncs.
 *  - I/O errors on the read operations from number `bad_read` on.
 *  - a sync that takes `sync_us`.
 *  - counters for read operations, written sectors and syncs.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/blkdev.h"
#include "../include/boot_media.h"
#include "../include/fat32.h"
#include "../include/files_mount.h"
#include "../include/kernel_cmd.h"
#include "../include/littlefs_slm.h"
#include "../include/persistent_lfs_store.h"
#include "../include/pmm.h"
#include "../include/ramdisk.h"
#include "../include/sched.h"
#include "../include/shell.h"
#include "../include/shell_internal.h"
#include "../include/smp.h"
#include "../include/string.h"
#include "../include/task.h"
#include "../include/timer.h"
#include "../include/uart.h"
#include "../lib/fatfs/ff.h"
#include <stdbool.h>
#include <stdint.h>

#define SEC              512u
#define CARD_SECTORS     (4u * 1024u * 1024u / SEC)     /* FAT16, 512 B clusters */
#define CARD32_SECTORS   (40u * 1024u * 1024u / SEC)    /* FAT32 */
#define STORE_BYTES      (128u * 1024u)
#define STORE_SECTORS    (STORE_BYTES / SEC)
#define UNDO_MAX         2048u
#define VOL              "0:"
#define STORE            PERSISTENT_LFS_STORE_PATH
#define DELTA            STORE ".delta"
#define NEVER            0xFFFFFFFFu

static struct {
    struct blkdev  dev;
    struct blkdev *disk;
    uint32_t cut_after;             /* sector writes left before the cut */
    bool     cut;
    uint32_t seed;
    bool     newest_only;
    uint32_t err_lo, err_hi;        /* sector range that fails ... */
    uint32_t read_errs, write_errs; /* ... this many more times */
    bool     sync_fails;
    uint32_t bad_read, bad_reads;   /* read operation that fails first, how many */
    uint32_t sync_us;
    uint32_t reads, writes, syncs;
    uint32_t sync_calls;            /* failed ones included */
    uint32_t undo_count;
    uint32_t undo_lba[UNDO_MAX];
    uint8_t *undo;
    uint8_t  touched[CARD32_SECTORS / 8]; /* sectors written since the snapshot */
} card;

static uint8_t *g_snap;             /* card image to return to */
static uint8_t  g_mkfs_work[4096];
static uint8_t  g_sec[SEC];
static uint32_t g_store_lba[STORE_SECTORS];

/* A failed assert returns from its own function only. STEP ends the caller
 * too; CHECK is the assert for functions that return a value. */
#define STEP(call)    do { call; if (Unity.current_test_failed) { return; } } while (0)
#define CHECK(c, ret) do { if (!(c)) { unity_fail(__FILE__, __LINE__, #c); return (ret); } } while (0)

/* ---- Card model ---- */

static uint32_t next_random(void)
{
    card.seed = card.seed * 1664525u + 1013904223u;
    return card.seed >> 16;
}

static bool range_fails(uint32_t lba, uint32_t n, uint32_t *left)
{
    if (*left == 0 || lba >= card.err_hi || lba + n <= card.err_lo) {
        return false;
    }
    if (*left != NEVER) {
        (*left)--;
    }
    return true;
}

static int card_read_op(struct blkdev *dev, uint32_t lba, uint32_t off, void *buf, uint32_t size)
{
    (void)dev;
    const uint32_t nth = card.reads++;
    if ((nth >= card.bad_read && nth - card.bad_read < card.bad_reads) ||
        range_fails(lba, size / SEC, &card.read_errs)) {
        return BLKDEV_ERR_IO;
    }
    return card.disk->ops->read(card.disk, lba, off, buf, size);
}

/* Write a sector to the medium, past the fault model. */
static void disk_put(uint32_t lba, const void *buf)
{
    card.touched[lba / 8u] |= (uint8_t)(1u << (lba % 8u));
    (void)card.disk->ops->prog(card.disk, lba, 0, buf, SEC);
}

static void power_cut(void)
{
    card.cut = true;
    for (uint32_t i = 0; i < card.undo_count; i++) {
        const bool lost = card.newest_only ? i + 1 < card.undo_count : (next_random() & 1u) != 0;
        if (lost) {
            (void)card.disk->ops->prog(card.disk, card.undo_lba[i], 0, card.undo + i * SEC, SEC);
        }
    }
}

static int card_prog_op(struct blkdev *dev, uint32_t lba, uint32_t off, const void *buf,
                        uint32_t size)
{
    (void)dev;
    CHECK(off == 0 && size % SEC == 0, BLKDEV_ERR_INVAL);
    if (range_fails(lba, size / SEC, &card.write_errs)) {
        return BLKDEV_ERR_IO;
    }
    for (uint32_t i = 0; i < size / SEC && !card.cut; i++) {
        if (card.cut_after != NEVER) {
            if (card.cut_after == 0) {
                power_cut();
                break;
            }
            card.cut_after--;
            uint32_t u = 0;
            while (u < card.undo_count && card.undo_lba[u] != lba + i) {
                u++;
            }
            if (u == card.undo_count) {
                CHECK(u < UNDO_MAX, BLKDEV_ERR_IO);
                (void)card.disk->ops->read(card.disk, lba + i, 0, card.undo + u * SEC, SEC);
                card.undo_lba[card.undo_count++] = lba + i;
            }
        }
        card.writes++;
        disk_put(lba + i, (const uint8_t *)buf + i * SEC);
    }
    return BLKDEV_OK;
}

static int card_sync_op(struct blkdev *dev)
{
    (void)dev;
    if (!card.cut && card.cut_after == 0) {
        power_cut();
    }
    card.sync_calls++;
    if (card.sync_fails) {
        return BLKDEV_ERR_IO;
    }
    card.syncs++;
    card.undo_count = 0;
    timer_busy_wait_us(card.sync_us);
    return BLKDEV_OK;
}

static const struct blkdev_ops card_ops = {
    .read = card_read_op,
    .prog = card_prog_op,
    .sync = card_sync_op,
};

/* Cut number k of a sweep: each cut point with both kinds of loss. */
static void card_cut_at(uint32_t k, uint32_t writes)
{
    card.seed = k * 7919u;
    card.newest_only = (k & 1u) != 0;
    card.cut_after = writes;
}

/* Power on again: no faults, nothing buffered. */
static void card_power_on(void)
{
    card.cut_after = NEVER;
    card.cut = false;
    card.undo_count = 0;
    card.err_lo = 0;
    card.err_hi = NEVER;
    card.read_errs = 0;
    card.write_errs = 0;
    card.sync_fails = false;
    card.bad_read = NEVER;
    card.bad_reads = 0;
    card.sync_us = 0;
    card.reads = 0;
    card.writes = 0;
    card.syncs = 0;
}

static void card_snapshot(void)
{
    TEST_ASSERT_EQUAL_INT(BLKDEV_OK, card.disk->ops->read(card.disk, 0, 0, g_snap,
                                                          CARD_SECTORS * SEC));
    memset(card.touched, 0, sizeof(card.touched));
}

static void card_restore(void)
{
    for (uint32_t lba = 0; lba < CARD_SECTORS; lba++) {
        if (card.touched[lba / 8u] & (1u << (lba % 8u))) {
            (void)card.disk->ops->prog(card.disk, lba, 0, g_snap + lba * SEC, SEC);
        }
    }
    memset(card.touched, 0, sizeof(card.touched));
    card_power_on();
}

static void fat_mount(FATFS *fs)
{
    fatfs_disk_attach(&card.dev);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(fs, VOL, 1));
}

static void fat_unmount(void)
{
    (void)f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
}

static void card_create(uint32_t sectors, BYTE fmt)
{
    LBA_t plist[] = { 100, 0, 0, 0 };
    MKFS_PARM opt = { .fmt = fmt, .n_fat = 2, .align = 1, .n_root = 0, .au_size = SEC };
    FATFS fs;

    memset(&card, 0, sizeof(card));
    card_power_on();
    card.undo = pmm_alloc_pages(UNDO_MAX * SEC / PAGE_SIZE);
    g_snap = pmm_alloc_pages(CARD_SECTORS * SEC / PAGE_SIZE);
    card.disk = ramdisk_create("test_card", SEC, sectors);
    TEST_ASSERT_NOT_NULL(card.undo);
    TEST_ASSERT_NOT_NULL(g_snap);
    TEST_ASSERT_NOT_NULL(card.disk);
    card.dev = *card.disk;
    card.dev.ops = &card_ops;

    fatfs_disk_attach(&card.dev);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_fdisk(0, plist, g_mkfs_work));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkfs(VOL, &opt, g_mkfs_work, sizeof(g_mkfs_work)));
    STEP(fat_mount(&fs));
    TEST_ASSERT_EQUAL_INT(fmt == FM_FAT32 ? FS_FAT32 : FS_FAT16, fs.fs_type);
    fat_unmount();
    boot_media_test_set_device(&card.dev);
    persistent_lfs_store_test_set_size(STORE_BYTES);
}

/* Also runs after a failed assert (tearDown is shared, so it is called from
 * the RUN wrapper below). */
static void card_destroy(void)
{
    fatfs_disk_detach();
    boot_media_test_clear_device();
    persistent_lfs_store_test_set_size(0);
    if (card.disk) {
        ramdisk_destroy(card.disk);
    }
    if (card.undo) {
        pmm_free_pages(card.undo, UNDO_MAX * SEC / PAGE_SIZE);
    }
    if (g_snap) {
        pmm_free_pages(g_snap, CARD_SECTORS * SEC / PAGE_SIZE);
    }
    card.disk = NULL;
    card.undo = NULL;
    g_snap = NULL;
}

/* ---- Helpers ---- */

static void fat_put(const char *path, const void *data, UINT size)
{
    FIL fp;
    UINT n = 0;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, path, FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, data, size, &n));
    TEST_ASSERT_EQUAL_UINT(size, n);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

static bool fat_exists(const char *path)
{
    FATFS fs;
    FILINFO fno;
    fat_mount(&fs);
    FRESULT res = f_stat(path, &fno);
    fat_unmount();
    CHECK(res == FR_OK || res == FR_NO_FILE || res == FR_NO_PATH, false);
    return res == FR_OK;
}

static bool fat_has(const char *path, const void *data, UINT size)
{
    static uint8_t buf[8192];
    FATFS fs;
    FIL fp;
    UINT n = 0;
    CHECK(size < sizeof(buf), false);
    fat_mount(&fs);
    FRESULT res = f_open(&fp, path, FA_READ);
    if (res == FR_OK) {
        res = f_read(&fp, buf, sizeof(buf), &n);
        (void)f_close(&fp);
    }
    fat_unmount();
    return res == FR_OK && n == size && memcmp(buf, data, size) == 0;
}

/* Make `path` a second name for the clusters of `target`, as a power cut
 * inside f_rename() does. FAT16. */
static void fat_second_name(const char *path, const char *target)
{
    FATFS fs;
    FIL fp;
    STEP(fat_mount(&fs));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, target, FA_READ));
    const uint16_t clust = (uint16_t)fp.obj.sclust;
    const uint32_t size = (uint32_t)f_size(&fp);
    (void)f_close(&fp);
    STEP(fat_put(path, "", 0));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, path, FA_READ));
    memcpy(fp.dir_ptr + 26, &clust, 2);
    memcpy(fp.dir_ptr + 28, &size, 4);
    disk_put((uint32_t)fp.dir_sect, fs.win);
    fat_unmount();
}

static int put_text(struct files_store *s, const char *path, const char *text)
{
    return littlefs_put_file(s->mnt, path, text, strlen(text));
}

static bool has_text(struct files_store *s, const char *path, const char *text)
{
    char buf[600];
    int f = littlefs_file_open(s->mnt, path, LFS_O_RDONLY);
    if (f < 0) {
        return false;
    }
    int n = littlefs_file_read(s->mnt, f, buf, sizeof(buf));
    (void)littlefs_file_close(s->mnt, f);
    return n == (int)strlen(text) && memcmp(buf, text, (size_t)n) == 0;
}

static bool has_file(struct files_store *s, const char *path)
{
    struct lfs_entry_info info;
    return littlefs_stat_path(s->mnt, path, &info) == 0;
}

/* A boot that has to find a store, new or old. */
static void boot(struct files_store *s)
{
    TEST_ASSERT_TRUE(files_store_mount("test_store", s));
    files_store_commit(s);
    TEST_ASSERT_TRUE(card.cut || persistent_lfs_store_is_committed(s->dev));
}

/* Card with a store that holds /a = "one". */
static void make_store(void)
{
    struct files_store s;
    STEP(boot(&s));
    TEST_ASSERT_TRUE(s.created);
    TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/a", "one"));
    files_store_unmount(&s);
}

/* Card sector of a file's first cluster, and the FAT layout (FAT16). */
static uint32_t file_start(const char *path, FATFS *fs, DWORD *clust)
{
    FIL fp;
    *clust = 2;
    fat_mount(fs);
    CHECK(f_open(&fp, path, FA_READ) == FR_OK, 0);
    *clust = fp.obj.sclust;
    (void)f_close(&fp);
    fat_unmount();
    return (uint32_t)(fs->database + (*clust - 2u) * fs->csize);
}

static uint16_t fat16_get(const FATFS *fs, uint32_t clust)
{
    uint16_t v;
    (void)card.disk->ops->read(card.disk, (uint32_t)fs->fatbase + clust / 256u, 0, g_sec, SEC);
    memcpy(&v, g_sec + (clust % 256u) * 2u, 2);
    return v;
}

static void fat16_set(const FATFS *fs, uint32_t clust, uint16_t v)
{
    const uint32_t lba = (uint32_t)fs->fatbase + clust / 256u;
    (void)card.disk->ops->read(card.disk, lba, 0, g_sec, SEC);
    memcpy(g_sec + (clust % 256u) * 2u, &v, 2);
    disk_put(lba, g_sec);
}

/* Fill g_store_lba from the FAT (one sector per cluster); returns the
 * number of breaks in the chain. */
static uint32_t map_store(void)
{
    FATFS fs;
    DWORD c;
    uint32_t breaks = 0;
    (void)file_start(STORE, &fs, &c);
    for (uint32_t i = 0; i < STORE_SECTORS; i++) {
        g_store_lba[i] = (uint32_t)fs.database + c - 2u;
        uint16_t next = fat16_get(&fs, c);
        if (next < 0xFFF8u && next != c + 1u) {
            breaks++;
        }
        c = next;
    }
    CHECK(c >= 0xFFF8u, 0);
    return breaks;
}

/* Every sector that differs from the snapshot belongs to the store. */
static void assert_only_store_changed(void)
{
    for (uint32_t lba = 0; lba < CARD_SECTORS; lba++) {
        if (!(card.touched[lba / 8u] & (1u << (lba % 8u)))) {
            continue;
        }
        (void)card.disk->ops->read(card.disk, lba, 0, g_sec, SEC);
        if (memcmp(g_sec, g_snap + lba * SEC, SEC) == 0) {
            continue;
        }
        bool inside = false;
        for (uint32_t i = 0; i < STORE_SECTORS && !inside; i++) {
            inside = g_store_lba[i] == lba;
        }
        TEST_ASSERT_TRUE_MESSAGE(inside, "a write landed outside files.lfs");
    }
}

/* ---- Tests ---- */

static void round_trip(void)
{
    struct files_store s;
    STEP(make_store());
    STEP(boot(&s));
    TEST_ASSERT_FALSE(s.created);
    TEST_ASSERT_TRUE(has_text(&s, "/a", "one"));
    TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/a", "two"));
    files_store_unmount(&s);
    STEP(boot(&s));
    TEST_ASSERT_TRUE(has_text(&s, "/a", "two"));
    files_store_unmount(&s);
}

static void test_store_round_trip_fat16(void)
{
    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(round_trip());
    TEST_ASSERT_FALSE(fat_exists(PERSISTENT_LFS_NEW_PATH));
}

static void test_store_round_trip_fat32(void)
{
    STEP(card_create(CARD32_SECTORS, FM_FAT32));
    STEP(round_trip());
    TEST_ASSERT_FALSE(fat_exists(PERSISTENT_LFS_NEW_PATH));
}

static void test_store_unchanged_boot_writes_nothing(void)
{
    struct files_store s;
    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_store());
    card_power_on();
    STEP(boot(&s));
    TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/a", "one"));
    files_store_unmount(&s);
    TEST_ASSERT_EQUAL_UINT(0, card.writes);
}

/* The chain is in pieces between other files: the store works and neither
 * the other files nor the FAT change. */
static void test_store_fragmented_file_stays_in_its_chain(void)
{
    FATFS fs;
    struct files_store s;
    char name[16];

    STEP(card_create(CARD_SECTORS, FM_FAT));
    memset(g_mkfs_work, 0xA5, sizeof(g_mkfs_work));
    STEP(fat_mount(&fs));
    for (int i = 0; i < 60; i++) {
        uart_snprintf(name, sizeof(name), "0:/f%d", i);
        STEP(fat_put(name, g_mkfs_work, 3 * SEC));
    }
    for (int i = 0; i < 60; i += 2) {
        uart_snprintf(name, sizeof(name), "0:/f%d", i);
        TEST_ASSERT_EQUAL_INT(FR_OK, f_unlink(name));
    }
    fat_unmount();
    STEP(make_store());
    TEST_ASSERT_TRUE(map_store() >= 20);
    STEP(card_snapshot());

    STEP(boot(&s));
    memset(g_mkfs_work, 'x', sizeof(g_mkfs_work));
    for (int i = 0; i < 12; i++) {
        uart_snprintf(name, sizeof(name), "/big%d", i % 6);
        g_mkfs_work[0] = (uint8_t)('a' + i);
        TEST_ASSERT_EQUAL_INT(0, littlefs_put_file(s.mnt, name, g_mkfs_work,
                                                   sizeof(g_mkfs_work)));
    }
    files_store_unmount(&s);
    TEST_ASSERT_TRUE(card.writes > 12 * 8);
    STEP(assert_only_store_changed());
    STEP(boot(&s));
    TEST_ASSERT_TRUE(has_text(&s, "/a", "one"));
    TEST_ASSERT_TRUE(has_file(&s, "/big5"));
    files_store_unmount(&s);
}

static void test_store_card_full(void)
{
    FATFS fs;
    FIL fp;
    UINT n;
    DWORD before, after;
    FATFS *pfs;
    struct files_store s;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(fat_mount(&fs));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkdir(PERSISTENT_LFS_STORE_DIR));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_getfree(VOL, &before, &pfs));
    /* Leave half of what the store needs. */
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, "0:/fill", FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_lseek(&fp, (FSIZE_t)(before - STORE_SECTORS / 2) * SEC));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, "x", 0, &n));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_getfree(VOL, &before, &pfs));
    fat_unmount();

    TEST_ASSERT_FALSE(files_store_mount("test_store", &s));
    TEST_ASSERT_FALSE(fat_exists(STORE));
    TEST_ASSERT_FALSE(fat_exists(PERSISTENT_LFS_NEW_PATH));
    STEP(fat_mount(&fs));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_getfree(VOL, &after, &pfs));
    fat_unmount();
    TEST_ASSERT_EQUAL_UINT(before, after);
}

/* Power cut at every sector write of the first creation, boot-file writes
 * included. The next boot has a working store and no leftovers. */
static void test_store_power_cut_during_creation(void)
{
    static uint8_t kernel[6000];
    static const char config[] = "kernel=kernel_2712.img\n";
    struct files_store s;
    uint32_t cuts = 0, kept = 0;
    bool done = false;
    FATFS fs;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    for (size_t i = 0; i < sizeof(kernel); i++) {
        kernel[i] = (uint8_t)(i * 7u + i / 256u);
    }
    STEP(fat_mount(&fs));
    STEP(fat_put("0:/kernel_2712.img", kernel, sizeof(kernel)));
    STEP(fat_put("0:/config.txt", config, sizeof(config)));
    fat_unmount();
    STEP(card_snapshot());
    for (uint32_t k = 0; !done; k++) {
        card_restore();
        card_cut_at(k, k / 2);
        if (files_store_mount("test_store", &s)) {
            if (s.created) {
                (void)put_text(&s, "/seed", "boot file");
            }
            files_store_commit(&s);
            files_store_unmount(&s);
        }
        done = !card.cut;
        cuts += card.cut;

        card_power_on();
        TEST_ASSERT_TRUE(fat_has("0:/kernel_2712.img", kernel, sizeof(kernel)));
        TEST_ASSERT_TRUE(fat_has("0:/config.txt", config, sizeof(config)));
        STEP(boot(&s));
        TEST_ASSERT_EQUAL(!s.created, has_text(&s, "/seed", "boot file"));
        kept += !s.created;
        TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/a", "one"));
        files_store_unmount(&s);
        TEST_ASSERT_FALSE(fat_exists(PERSISTENT_LFS_NEW_PATH));
        TEST_ASSERT_FALSE(fat_exists(PERSISTENT_LFS_STORE_DIR "/files1.bad"));
        STEP((void)map_store());          /* the chain is whole */
        STEP(boot(&s));
        TEST_ASSERT_TRUE(has_text(&s, "/a", "one"));
        files_store_unmount(&s);
    }
    uart_printf("  %u cuts during creation\n", (unsigned)cuts);
    TEST_ASSERT_TRUE(cuts > 20);
    TEST_ASSERT_TRUE(kept >= 1);
}

/* Power cut at every sector write of a series of file changes: what was
 * finished before the cut is there, the change under way is there or not,
 * and no sector outside files.lfs changed. */
static void test_store_power_cut_during_writes(void)
{
    static char big[2][600];
    struct files_store s;
    uint32_t cuts = 0;
    bool done = false;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    memset(big[0], 'p', sizeof(big[0]) - 1);
    memset(big[1], 'q', sizeof(big[1]) - 1);
    STEP(make_store());
    STEP(boot(&s));
    TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/b", big[0]));
    TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/gone", "x"));
    files_store_unmount(&s);
    STEP((void)map_store());
    STEP(card_snapshot());

    for (uint32_t k = 0; !done; k++) {
        int step = 0;
        card_restore();
        card_cut_at(k, k / 2);
        STEP(boot(&s));
        (void)put_text(&s, "/a", "two");
        step += !card.cut;
        (void)put_text(&s, "/b", big[1]);
        step += !card.cut;
        (void)littlefs_rename(s.mnt, "/a", "/c");
        step += !card.cut;
        (void)littlefs_remove(s.mnt, "/gone");
        step += !card.cut;
        (void)put_text(&s, "/b", big[0]);
        step += !card.cut;
        files_store_unmount(&s);
        done = !card.cut;
        cuts += card.cut;
        STEP(assert_only_store_changed());

        card_power_on();
        STEP(boot(&s));
        TEST_ASSERT_FALSE(s.created);
        const bool a1 = has_text(&s, "/a", "one"), a2 = has_text(&s, "/a", "two");
        const bool b0 = has_text(&s, "/b", big[0]), b1 = has_text(&s, "/b", big[1]);
        const bool c = has_text(&s, "/c", "two"), gone = has_file(&s, "/gone");
        /* After each finished step, its result or the next one's. */
        TEST_ASSERT_EQUAL_INT(1, a1 + a2 + c);
        TEST_ASSERT_TRUE(step == 0 ? a1 || a2 : step <= 2 ? a2 || c : c);
        TEST_ASSERT_TRUE(step == 0 ? b0 : step == 1 ? b0 || b1 : step <= 3 ? b1 : b0 || b1);
        TEST_ASSERT_TRUE(step < 3 ? gone : step == 3 ? true : !gone);
        TEST_ASSERT_TRUE(step < 5 || b0);
        files_store_unmount(&s);
    }
    uart_printf("  %u cuts during writes\n", (unsigned)cuts);
    TEST_ASSERT_TRUE(cuts > 20);
}

/* Break the store with `kind`; every one is damage, not a card error. */
static void break_store(int kind)
{
    FATFS fs;
    DWORD c;
    uint32_t lba = file_start(STORE, &fs, &c);
    const uint32_t second = fat16_get(&fs, c);

    switch (kind) {
    case 0:     /* both superblock blocks zeroed */
    case 1:     /* both superblock blocks random */
        for (uint32_t i = 0; i < 16; i++) {
            for (uint32_t k = 0; k < SEC; k++) {
                g_sec[k] = kind ? (uint8_t)next_random() : 0;
            }
            disk_put(lba + i, g_sec);
        }
        break;
    case 2: fat16_set(&fs, second, 0xFFFFu); break;                /* too short */
    case 3: fat16_set(&fs, second, (uint16_t)c); break;            /* a loop */
    case 4: fat16_set(&fs, second, 0); break;                      /* a free cluster */
    case 5: fat16_set(&fs, second, (uint16_t)fs.n_fatent); break;  /* out of range */
    case 6:                                                        /* wrong size */
    default: {
        FIL fp;
        STEP(fat_mount(&fs));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, STORE, FA_WRITE));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_lseek(&fp, kind == 6 ? 1000 : STORE_BYTES / 2));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_truncate(&fp));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
        fat_unmount();
        break;
    }
    }
}

static void test_store_damage_is_set_aside(void)
{
    struct files_store s;
    FATFS fs;
    DWORD old_start, kept_start, new_start;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_store());
    STEP(card_snapshot());
    for (int kind = 0; kind < 8; kind++) {
        uart_printf("  damage kind %d\n", kind);
        card_restore();
        card.seed = 1551;
        STEP(break_store(kind));
        STEP((void)file_start(STORE, &fs, &old_start));

        TEST_ASSERT_TRUE(files_store_mount("test_store", &s));
        TEST_ASSERT_TRUE(s.created);
        files_store_commit(&s);
        TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/new", "new"));
        files_store_unmount(&s);
        STEP((void)file_start(PERSISTENT_LFS_STORE_DIR "/files1.bad", &fs, &kept_start));
        STEP((void)file_start(STORE, &fs, &new_start));
        TEST_ASSERT_EQUAL_UINT(old_start, kept_start);
        TEST_ASSERT_TRUE(new_start != old_start);

        STEP(boot(&s));
        TEST_ASSERT_FALSE(s.created);
        TEST_ASSERT_TRUE(has_text(&s, "/new", "new"));
        files_store_unmount(&s);
    }
}

/* Four damaged stores are kept. The fifth stays in place, untouched. */
static void test_store_set_aside_is_bounded(void)
{
    struct files_store s;
    char name[40];

    STEP(card_create(CARD_SECTORS, FM_FAT));
    for (int i = 1; i <= PERSISTENT_LFS_MAX_BAD + 1; i++) {
        STEP(boot(&s));
        TEST_ASSERT_TRUE(s.created);
        files_store_unmount(&s);
        STEP(break_store(0));
        if (i > 1) {
            uart_snprintf(name, sizeof(name), PERSISTENT_LFS_STORE_DIR "/files%d.bad", i - 1);
            TEST_ASSERT_TRUE(fat_exists(name));
        }
    }
    card_power_on();
    TEST_ASSERT_FALSE(files_store_mount("test_store", &s));
    TEST_ASSERT_EQUAL_UINT(0, card.writes);
    TEST_ASSERT_TRUE(fat_exists(STORE));
}

/* Power cut while a damaged store is renamed and replaced. */
static void test_store_power_cut_during_set_aside(void)
{
    struct files_store s;
    bool done = false;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_store());
    STEP(break_store(0));
    STEP(card_snapshot());
    for (uint32_t k = 0; !done; k++) {
        card_restore();
        card_cut_at(k, k / 2);
        if (files_store_mount("test_store", &s)) {
            files_store_commit(&s);
            files_store_unmount(&s);
        }
        done = !card.cut;
        card_power_on();
        STEP(boot(&s));
        files_store_unmount(&s);
        TEST_ASSERT_TRUE(fat_exists(PERSISTENT_LFS_STORE_DIR "/files1.bad"));
        TEST_ASSERT_FALSE(fat_exists(PERSISTENT_LFS_STORE_DIR "/files2.bad"));
    }
}

/* A card that fails reads is not a damaged store: nothing is written, and
 * the store is back when the card is. */
static void test_store_read_errors_are_not_damage(void)
{
    struct files_store s;
    FATFS fs;
    DWORD c;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_store());
    STEP(card_snapshot());
    const uint32_t data = file_start(STORE, &fs, &c);
    const uint32_t ranges[][2] = {
        { data, data + STORE_SECTORS },                             /* content */
        { (uint32_t)fs.fatbase, (uint32_t)fs.fatbase + 1 },         /* chain */
        { (uint32_t)fs.dirbase, (uint32_t)fs.database },            /* root dir */
        { 0, 1 },                                                   /* MBR */
    };
    for (size_t r = 0; r < sizeof(ranges) / sizeof(ranges[0]); r++) {
        /* 1, 2, 4, ... failing reads, then a card that never answers. */
        for (uint32_t errs = 1; errs != 0; errs = errs == 64 ? NEVER : errs == NEVER ? 0 : errs * 2) {
            card_restore();
            card.err_lo = ranges[r][0];
            card.err_hi = ranges[r][1];
            card.read_errs = errs;
            const bool ok = files_store_mount("test_store", &s);
            if (ok) {
                TEST_ASSERT_FALSE(s.created);
                files_store_unmount(&s);
            }
            TEST_ASSERT_FALSE(ok && errs == NEVER);
            TEST_ASSERT_EQUAL_UINT(0, card.writes);
            card_power_on();
            STEP(boot(&s));
            TEST_ASSERT_TRUE(has_text(&s, "/a", "one"));
            files_store_unmount(&s);
        }
    }
}

/* A failed sync is reported, later changes wait for it, and the data gets to
 * the card once the card works again. */
static void test_store_write_error_then_recovery(void)
{
    struct files_store s;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_store());
    STEP(boot(&s));
    card.write_errs = NEVER;
    TEST_ASSERT_TRUE(put_text(&s, "/a", "two") < 0);
    TEST_ASSERT_TRUE(put_text(&s, "/b", "two") < 0);
    card.write_errs = 0;
    TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/b", "three"));
    files_store_unmount(&s);
    STEP(boot(&s));
    TEST_ASSERT_FALSE(s.created);
    TEST_ASSERT_TRUE(has_text(&s, "/b", "three"));
    TEST_ASSERT_TRUE(has_text(&s, "/a", "one") || has_text(&s, "/a", "two"));
    files_store_unmount(&s);
}

/* Rebuild what the first version of the store left: an image, the changes
 * after it in files.lfs.delta, and the delta before that as .delta.bak. */
static void make_old_format(void)
{
    struct { uint32_t magic, image_bytes, block_size, first, count, reserved[3]; } h = {
        .magic = 0x3146444Cu, .image_bytes = STORE_BYTES, .block_size = 4096,
        .first = 0, .count = STORE_BYTES / 4096,
    };
    const size_t pages = (STORE_BYTES + PAGE_SIZE) / PAGE_SIZE;
    uint8_t *buf = pmm_alloc_pages(pages);
    struct files_store s;
    FATFS fs;
    FIL fp;
    UINT n;

    TEST_ASSERT_NOT_NULL(buf);
    memcpy(buf, &h, sizeof(h));
    STEP(make_store());                               /* the image: /a = one */
    uint8_t *image = pmm_alloc_pages(pages);
    TEST_ASSERT_NOT_NULL(image);
    for (int round = 0; round < 3; round++) {   /* 0 image, 1 .bak, 2 delta */
        if (round) {
            STEP(boot(&s));
            TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/a", round == 1 ? "older" : "newest"));
            files_store_unmount(&s);
        }
        STEP(fat_mount(&fs));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, STORE, FA_READ));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_read(&fp, round ? buf + sizeof(h) : image,
                                            STORE_BYTES, &n));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
        if (round) {
            STEP(fat_put(round == 1 ? "0:/old" : "0:/new", buf, sizeof(h) + STORE_BYTES));
        }
        fat_unmount();
    }
    STEP(fat_mount(&fs));
    STEP(fat_put(STORE, image, STORE_BYTES));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_rename("0:/old", DELTA ".bak"));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_rename("0:/new", DELTA));
    fat_unmount();
    pmm_free_pages(image, pages);
    pmm_free_pages(buf, pages);
}

static void test_store_loads_old_delta_format(void)
{
    struct files_store s;
    uint32_t cuts = 0;
    bool done = false;
    FATFS fs;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_old_format());
    STEP(card_snapshot());

    /* A cut anywhere in the merge leaves the newest content readable. */
    for (uint32_t k = 0; !done; k++) {
        card_restore();
        card_cut_at(k, k < 24 ? k / 2 : 12 + (k - 24) / 2 * 5);
        if (files_store_mount("test_store", &s)) {
            files_store_unmount(&s);
        }
        done = !card.cut;
        cuts += card.cut;
        card_power_on();
        STEP(boot(&s));
        TEST_ASSERT_FALSE(s.created);
        TEST_ASSERT_TRUE(has_text(&s, "/a", "newest"));
        TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/a", "after"));
        files_store_unmount(&s);
        TEST_ASSERT_FALSE(fat_exists(DELTA));
        TEST_ASSERT_FALSE(fat_exists(DELTA ".bak"));
        STEP(boot(&s));               /* the delta is not applied a second time */
        TEST_ASSERT_TRUE(has_text(&s, "/a", "after"));
        files_store_unmount(&s);
    }
    uart_printf("  %u cuts during the merge\n", (unsigned)cuts);

    /* A torn delta file: the one before it counts, as in the old code. */
    card_restore();
    STEP(fat_mount(&fs));
    STEP(fat_put(DELTA, "torn", 4));
    fat_unmount();
    STEP(boot(&s));
    TEST_ASSERT_TRUE(has_text(&s, "/a", "older"));
    files_store_unmount(&s);
}

/*
 * Boot the snapshot once for every read operation, with that one failing (the
 * odd passes) or with it and all later ones failing. When the mount succeeds
 * a file is written. Whatever happened, no new store is started, and the next
 * two boots read the newest content: `before`, or the file written here.
 */
static void sweep_read_errors(const char *before)
{
    struct files_store s;
    uint32_t mounts = 0, passes = 0;
    bool done = false;

    for (uint32_t k = 0; !done; k++) {
        card_restore();
        card.bad_read = k / 2;
        card.bad_reads = (k & 1u) ? 1 : NEVER;
        const bool ok = files_store_mount("test_store", &s);
        done = card.reads <= card.bad_read;
        card_power_on();                          /* the card works again */
        if (ok) {
            TEST_ASSERT_FALSE(s.created);
            TEST_ASSERT_TRUE(persistent_lfs_store_is_committed(s.dev));
            TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/a", "after"));
            files_store_unmount(&s);
        }
        for (int n = 0; n < 2; n++) {
            STEP(boot(&s));
            TEST_ASSERT_FALSE(s.created);
            TEST_ASSERT_TRUE_MESSAGE(has_text(&s, "/a", ok ? "after" : before),
                                     "older content came back");
            files_store_unmount(&s);
        }
        TEST_ASSERT_FALSE(fat_exists(DELTA));
        TEST_ASSERT_FALSE(fat_exists(STORE ".bak"));
        mounts += ok;
        passes++;
    }
    uart_printf("  %u read errors, %u mounts in spite of one\n", (unsigned)passes,
                (unsigned)mounts);
    TEST_ASSERT_TRUE(passes > 20);
    TEST_ASSERT_TRUE(mounts > 0 && mounts < passes);
}

static void test_store_read_errors_in_old_format(void)
{
    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_old_format());
    STEP(card_snapshot());
    STEP(sweep_read_errors("newest"));
}

/* Two names for one chain: the store keeps its clusters, and the names go. */
static void test_store_drops_second_names(void)
{
    struct files_store s;
    bool done = false;
    FATFS fs;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_old_format());
    STEP(fat_mount(&fs));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_unlink(DELTA ".bak"));
    fat_unmount();
    STEP(fat_second_name(DELTA ".bak", DELTA));
    STEP(fat_second_name(STORE ".bak", STORE));
    STEP(card_snapshot());
    for (uint32_t k = 0; !done; k++) {
        card_restore();
        card_cut_at(k, k < 24 ? k / 2 : 12 + (k - 24) / 2 * 5);
        if (files_store_mount("test_store", &s)) {
            files_store_unmount(&s);
        }
        done = !card.cut;
        card_power_on();
        STEP(boot(&s));
        TEST_ASSERT_FALSE(s.created);
        TEST_ASSERT_TRUE(has_text(&s, "/a", "newest"));
        files_store_unmount(&s);
        TEST_ASSERT_FALSE(fat_exists(DELTA));
        TEST_ASSERT_FALSE(fat_exists(DELTA ".bak"));
        TEST_ASSERT_FALSE(fat_exists(STORE ".bak"));
        STEP((void)map_store());
    }
}

/* Out of memory after files.new was allocated: the space is given back. */
static void test_store_out_of_memory_frees_new_file(void)
{
    struct files_store s;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    persistent_lfs_store_test_fail_alloc(true);
    const bool ok = files_store_mount("test_store", &s);
    persistent_lfs_store_test_fail_alloc(false);
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_FALSE(fat_exists(PERSISTENT_LFS_NEW_PATH));
    STEP(make_store());
}

/* `df` shows this figure: a slow sync is one section with interrupts off. */
static void test_store_reports_time_with_irqs_off(void)
{
    struct files_store s;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_store());
    STEP(boot(&s));
    card.sync_us = 50000;
    TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/a", "two"));
    card.sync_us = 0;
    TEST_ASSERT_TRUE(littlefs_max_irqs_off_us(s.mnt) >= 50000u);
    files_store_unmount(&s);
}

/* The old code renamed files.lfs away before it put the new image in place. */
static void test_store_adopts_old_backup_image(void)
{
    struct files_store s;
    bool done = false;
    FATFS fs;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_store());
    STEP(fat_mount(&fs));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_rename(STORE, STORE ".bak"));
    fat_unmount();
    STEP(card_snapshot());
    for (uint32_t k = 0; !done; k++) {            /* power cuts */
        card_restore();
        card_cut_at(k, k / 2);
        if (files_store_mount("test_store", &s)) {
            files_store_unmount(&s);
        }
        done = !card.cut;
        card_power_on();
        STEP(boot(&s));
        TEST_ASSERT_FALSE(s.created);
        TEST_ASSERT_TRUE(has_text(&s, "/a", "one"));
        files_store_unmount(&s);
        TEST_ASSERT_FALSE(fat_exists(STORE ".bak"));
        STEP((void)map_store());
    }
    STEP(sweep_read_errors("one"));
}

/* ---- sync and freeze (#1561) ---- */

/* Open /open and write `text`, without closing it. */
static int open_and_write(struct files_store *s, const char *text)
{
    int f = littlefs_file_open(s->mnt, "/open", LFS_O_WRONLY | LFS_O_CREAT);
    CHECK(f >= 0, -1);
    CHECK(littlefs_file_write(s->mnt, f, text, strlen(text)) == (int)strlen(text), -1);
    return f;
}

/* The power goes now: nothing reaches the card any more. */
static void cut_and_boot(struct files_store *s)
{
    card.cut = true;
    files_store_unmount(s);
    card_power_on();
    STEP(boot(s));
}

/* Without a sync the data of an open file is lost at a power cut, which shows
 * that the sync is what saves it. */
static void test_sync_saves_open_files(void)
{
    struct files_store s;
    const char *why;

    for (int synced = 0; synced <= 1; synced++) {
        STEP(card_create(CARD_SECTORS, FM_FAT));
        STEP(make_store());
        STEP(boot(&s));
        TEST_ASSERT_TRUE(open_and_write(&s, "text") >= 0);
        if (synced) {
            const uint32_t syncs = card.syncs;
            TEST_ASSERT_EQUAL_INT(FILES_SYNC_OK, files_store_sync(&s, false, &why));
            TEST_ASSERT_TRUE(card.syncs > syncs);
        }
        STEP(cut_and_boot(&s));
        TEST_ASSERT_EQUAL_INT(synced, has_text(&s, "/open", "text"));
        TEST_ASSERT_TRUE(has_text(&s, "/a", "one"));
        files_store_unmount(&s);
        card_destroy();
    }
}

static void test_sync_reports_every_failure(void)
{
    struct files_store s;
    const char *why;

    STEP(card_create(CARD_SECTORS, FM_FAT));

    /* A new store that never got onto the card. */
    TEST_ASSERT_TRUE(files_store_mount("test_store", &s));
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_FAILED, files_store_sync(&s, true, &why));
    TEST_ASSERT_NOT_NULL(why);
    files_store_unmount(&s);

    /* The card refuses the data of an open file. */
    STEP(make_store());
    STEP(boot(&s));
    int f = open_and_write(&s, "text");
    TEST_ASSERT_TRUE(f >= 0);
    card.write_errs = NEVER;
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_FAILED, files_store_sync(&s, true, &why));
    /* That file stays failed until it is closed, also with a working card:
     * LittleFS does not write it again. */
    card.write_errs = 0;
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_FAILED, files_store_sync(&s, true, &why));
    (void)littlefs_file_close(s.mnt, f);
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_OK, files_store_sync(&s, false, &why));

    /* A failed close is reported by the next sync, once, although the card
     * works again by then. */
    f = open_and_write(&s, "more");
    TEST_ASSERT_TRUE(f >= 0);
    card.write_errs = NEVER;
    TEST_ASSERT_TRUE(littlefs_file_close(s.mnt, f) < 0);
    card.write_errs = 0;
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_FAILED, files_store_sync(&s, true, &why));
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_OK, files_store_sync(&s, false, &why));

    /* A mkdir whose commit the card refuses leaves sectors pending that belong
     * to no open file: the sync of the store itself has to report them. */
    card.write_errs = NEVER;
    TEST_ASSERT_TRUE(littlefs_mkdir(s.mnt, "/x") < 0);
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_FAILED, files_store_sync(&s, false, &why));
    card.write_errs = 0;
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_OK, files_store_sync(&s, false, &why));

    /* A failed file sync, then a close, which returns 0 for such a file. */
    f = open_and_write(&s, "text");
    TEST_ASSERT_TRUE(f >= 0);
    card.write_errs = NEVER;
    TEST_ASSERT_TRUE(littlefs_file_sync(s.mnt, f) < 0);
    card.write_errs = 0;
    TEST_ASSERT_EQUAL_INT(0, littlefs_file_close(s.mnt, f));
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_FAILED, files_store_sync(&s, true, &why));
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_OK, files_store_sync(&s, false, &why));

    /* Nothing to write, but the card does not answer. */
    card.sync_fails = true;
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_FAILED, files_store_sync(&s, true, &why));
    card.sync_fails = false;

    /* No failed sync left the file system frozen. */
    TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/b", "two"));
    files_store_unmount(&s);
}

/* A full disk: the write fails, the close returns 0, and the next sync says
 * that something is missing. */
static void test_sync_reports_full_disk(void)
{
    static uint8_t block[4096];
    struct blkdev *disk = ramdisk_create("test_full", sizeof(block), 16);
    TEST_ASSERT_NOT_NULL(disk);
    struct lfs_mount *mnt = littlefs_mount(disk, true);
    TEST_ASSERT_NOT_NULL(mnt);

    int f = littlefs_file_open(mnt, "/full", LFS_O_WRONLY | LFS_O_CREAT);
    TEST_ASSERT_TRUE(f >= 0);
    int rc = 0;
    for (int i = 0; i < 32 && rc >= 0; i++) {
        rc = littlefs_file_write(mnt, f, block, sizeof(block));
    }
    TEST_ASSERT_EQUAL_INT(LFS_ERR_NOSPC, rc);
    TEST_ASSERT_EQUAL_INT(0, littlefs_file_close(mnt, f));
    TEST_ASSERT_TRUE(littlefs_sync(mnt, true) < 0);
    TEST_ASSERT_EQUAL_INT(0, littlefs_sync(mnt, false));

    (void)littlefs_unmount(mnt);
    ramdisk_destroy(disk);
}

static void test_freeze_stops_changes(void)
{
    struct files_store s;
    const char *why;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    STEP(make_store());
    STEP(boot(&s));
    int f = open_and_write(&s, "text");
    TEST_ASSERT_TRUE(f >= 0);
    TEST_ASSERT_EQUAL_INT(FILES_SYNC_OK, files_store_sync(&s, true, &why));

    const uint32_t writes = card.writes;
    TEST_ASSERT_EQUAL_INT(LITTLEFS_ERR_FROZEN, littlefs_file_write(s.mnt, f, "x", 1));
    TEST_ASSERT_EQUAL_INT(LITTLEFS_ERR_FROZEN, littlefs_file_truncate(s.mnt, f, 0));
    TEST_ASSERT_EQUAL_INT(LITTLEFS_ERR_FROZEN, put_text(&s, "/b", "two"));
    TEST_ASSERT_EQUAL_INT(LITTLEFS_ERR_FROZEN, littlefs_mkdir(s.mnt, "/d"));
    TEST_ASSERT_EQUAL_INT(LITTLEFS_ERR_FROZEN, littlefs_remove(s.mnt, "/a"));
    TEST_ASSERT_EQUAL_INT(LITTLEFS_ERR_FROZEN, littlefs_rename(s.mnt, "/a", "/c"));
    TEST_ASSERT_TRUE(has_text(&s, "/a", "one"));
    TEST_ASSERT_EQUAL_INT(0, littlefs_file_close(s.mnt, f));
    TEST_ASSERT_EQUAL_UINT(writes, card.writes);

    littlefs_thaw(s.mnt);
    TEST_ASSERT_EQUAL_INT(0, put_text(&s, "/b", "two"));
    files_store_unmount(&s);
    STEP(boot(&s));
    TEST_ASSERT_TRUE(has_text(&s, "/open", "text"));
    TEST_ASSERT_TRUE(has_text(&s, "/b", "two"));
    files_store_unmount(&s);
}

/* reboot, shutdown and kernel activate do not go on after a failed sync. If
 * one did, the test kernel would end here. */
static void test_commands_refuse_after_failed_sync(void)
{
    FATFS fs;

    STEP(card_create(CARD_SECTORS, FM_FAT));
    fat_mount(&fs);
    fat_put("0:/tryboot.img", "image", 5);
    fat_unmount();
    TEST_ASSERT_EQUAL_INT(0, shell_execute("sync"));
    /* Not registered yet when the suite runs on its own. */
    if (shell_execute("kernel status") != 0) {
        kernel_cmd_register_shell();
    }
    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel status"));
    card.sync_fails = true;
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("sync"));
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("reboot"));
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("shutdown"));
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("kernel activate"));
#if !defined(PLATFORM_RASPI5)   /* it resets a Pi 5 and returns elsewhere */
    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel activate force"));
#endif
    card.sync_fails = false;
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("sync now"));
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("reboot now"));
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("shutdown now"));
    TEST_ASSERT_NOT_EQUAL(0, shell_execute("kernel activate now"));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("write /mnt/files/after_sync.txt ok"));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("rm /mnt/files/after_sync.txt"));
}

#if defined(ENABLE_BOOT_TESTS)  /* the hooks exist only there */
static uint32_t leave_calls[2];
static bool leave_held_shell_lock;

static void leave_hook(bool power_off)
{
    const bool held = shell_mutation_pause();

    shell_mutation_resume(held);
    leave_held_shell_lock |= held;
    leave_calls[power_off]++;
}

static void set_flag(void *arg)
{
    *(volatile bool *)arg = true;
}

/* `force` is the way out when the store, the card or another command hangs:
 * it gets to the reset with the mount's lock held, without the shell lock,
 * without touching the card and without a sleep. For the last one a second
 * task waits for this CPU: interrupts are off, so it runs only if the command
 * gives the CPU up. */
static void test_force_waits_for_nothing(void)
{
    char sub_path[VFS_MAX_PATH];
    const char *sub = sub_path;
    struct lfs_mount *mnt = vfs_get_mount_ctx("/mnt/files/x", &sub);
    static volatile bool other_ran;

    TEST_ASSERT_NOT_NULL(mnt);
    STEP(card_create(CARD_SECTORS, FM_FAT));
    card.sync_fails = true;
    leave_calls[0] = leave_calls[1] = 0;
    leave_held_shell_lock = false;
    const uint32_t reads = card.reads;
    const uint32_t syncs = card.sync_calls;

    other_ran = false;
    const irq_flags_t flags = irq_save();
    struct task *other = task_create("leave-other", set_flag, (void *)&other_ran);
    if (other) {
        task_set_affinity(other, cpu_id());
        scheduler_add_task(other);
    }
    shell_leave_hook_for_test = leave_hook;
    littlefs_hold_for_test(mnt, true);
    const int rc_reboot = shell_execute("reboot force");
    const int rc_shutdown = shell_execute("shutdown force");
    littlefs_hold_for_test(mnt, false);
    shell_leave_hook_for_test = NULL;
    const bool gave_up_cpu = other_ran;
    irq_restore(flags);
    for (int i = 0; i < 100 && !other_ran; i++) {
        task_sleep_ms(10);
    }

    TEST_ASSERT_NOT_NULL(other);
    TEST_ASSERT_FALSE(gave_up_cpu);
    TEST_ASSERT_TRUE(other_ran);    /* so it was able to run */
    TEST_ASSERT_EQUAL_INT(0, rc_reboot);
    TEST_ASSERT_EQUAL_INT(0, rc_shutdown);
    TEST_ASSERT_EQUAL_UINT(1, leave_calls[0]);
    TEST_ASSERT_EQUAL_UINT(1, leave_calls[1]);
    TEST_ASSERT_FALSE(leave_held_shell_lock);
    TEST_ASSERT_EQUAL_UINT(reads, card.reads);
    TEST_ASSERT_EQUAL_UINT(syncs, card.sync_calls);
    card.sync_fails = false;
    TEST_ASSERT_EQUAL_INT(0, shell_execute("sync"));
}

static volatile bool waiter_left;
static volatile bool waiter_held_lock;

/* Undoes what a real reset would end: the lock and the freeze. */
static void waiter_hook(bool power_off)
{
    (void)power_off;
    waiter_held_lock = shell_mutation_pause();
    files_thaw();
    waiter_left = true;
}

static void reboot_entry(void *arg)
{
    (void)arg;
    (void)shell_execute("reboot");
}

/* Without `force`, a reboot waits for the command that another session runs
 * under the shell lock, such as `kernel promote`, and keeps the lock to the
 * end, so that no such command starts after the sync. */
static void test_reboot_waits_for_other_commands(void)
{
    STEP(card_create(CARD_SECTORS, FM_FAT));
    waiter_left = false;
    waiter_held_lock = false;
    shell_leave_hook_for_test = waiter_hook;

    const bool locked = shell_mutation_lock();
    struct task *t = task_create("reboot-waiter", reboot_entry, NULL);
    if (t) {
        scheduler_add_task(t);
    }
    task_sleep_ms(450);     /* more than the 300 ms before the reset */
    const bool left_early = waiter_left;
    shell_mutation_unlock(locked);
    for (int i = 0; t && i < 500 && !waiter_left; i++) {
        task_sleep_ms(10);
    }
    shell_leave_hook_for_test = NULL;

    TEST_ASSERT_TRUE(locked);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_FALSE(left_early);
    TEST_ASSERT_TRUE(waiter_left);
    TEST_ASSERT_TRUE(waiter_held_lock);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("write /mnt/files/after_wait.txt ok"));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("rm /mnt/files/after_wait.txt"));
}
#endif

/* ---- Runner ---- */

#define RUN_CARD_TEST(fn) do { RUN_TEST(fn); card_destroy(); } while (0)

int test_suite_files_store(void)
{
    uart_puts("\n[TEST] /mnt/files store on the SD card (#1551)\n");
    UNITY_BEGIN();
    RUN_CARD_TEST(test_store_round_trip_fat16);
    RUN_CARD_TEST(test_store_round_trip_fat32);
    RUN_CARD_TEST(test_store_unchanged_boot_writes_nothing);
    RUN_CARD_TEST(test_store_fragmented_file_stays_in_its_chain);
    RUN_CARD_TEST(test_store_card_full);
    RUN_CARD_TEST(test_store_power_cut_during_creation);
    RUN_CARD_TEST(test_store_power_cut_during_writes);
    RUN_CARD_TEST(test_store_damage_is_set_aside);
    RUN_CARD_TEST(test_store_set_aside_is_bounded);
    RUN_CARD_TEST(test_store_power_cut_during_set_aside);
    RUN_CARD_TEST(test_store_read_errors_are_not_damage);
    RUN_CARD_TEST(test_store_write_error_then_recovery);
    RUN_CARD_TEST(test_store_loads_old_delta_format);
    RUN_CARD_TEST(test_store_read_errors_in_old_format);
    RUN_CARD_TEST(test_store_drops_second_names);
    RUN_CARD_TEST(test_store_out_of_memory_frees_new_file);
    RUN_CARD_TEST(test_store_reports_time_with_irqs_off);
    RUN_CARD_TEST(test_store_adopts_old_backup_image);
    RUN_CARD_TEST(test_sync_saves_open_files);
    RUN_CARD_TEST(test_sync_reports_every_failure);
    RUN_TEST(test_sync_reports_full_disk);
    RUN_CARD_TEST(test_freeze_stops_changes);
    RUN_CARD_TEST(test_commands_refuse_after_failed_sync);
#if defined(ENABLE_BOOT_TESTS)
    RUN_CARD_TEST(test_force_waits_for_nothing);
    RUN_CARD_TEST(test_reboot_waits_for_other_commands);
#endif
    return UNITY_END();
}
