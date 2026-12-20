/*
 * test_kernel_cmd.c — `kernel` admin command surface tests.
 *
 * Stage 4 of dynamic-kernel-replace (#370). End-to-end exercise of
 * `kernel status / stage / activate / promote / rollback` against
 * the real driver stack:
 *
 *   /mnt/files (LittleFS-backed filesystem)  → source for `kernel stage`
 *   QEMU sdhci-pci + FAT32 partition 1    → destination
 *
 * Tests skip cleanly with `TEST_IGNORE` when QEMU is started without
 * `-device sdhci-pci` (production RASPI5 builds use the real card).
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/blkdev.h"
#include "../include/boot_media.h"
#include "../include/ramdisk.h"
#include "../include/sdhci.h"
#include "../include/fat32.h"
#include "../include/fat_entry.h"
#include "../include/shell_session.h"
#include "../include/pmm.h"
#include "../include/uart.h"
#include "../include/shell.h"
#include "../include/kernel_cmd.h"
#include "../include/cpu_boost.h"
#include "../include/task.h"
#include "../include/vfs.h"
#include "../include/sha256.h"
#include "../include/littlefs_slm.h"
#include "../include/littlefs_vfs.h"
#include "../lib/fatfs/ff.h"
#include "../lib/fatfs/diskio.h"
#include "../lib/littlefs/lfs.h"

#include <stdint.h>
#include <string.h>

/* The test source file lives in /mnt/files and is staged to the
 * SD card. Content is a fixed-size deterministic pattern so the
 * hash is reproducible across runs. */
#define SOURCE_VFS_PATH       "/mnt/files/test_kernel.img"
#define SOURCE_LFS_PATH       "/test_kernel.img"   /* relative to LFS root */
#define SOURCE_PAYLOAD_SIZE   (16u * 1024u)        /* 16 KB; spans many FAT clusters */

#define VOL                   "0:"
#define KERNEL_IMG_PATH       VOL "/kernel_2712.img"
#define TRYBOOT_IMG_PATH      VOL "/tryboot.img"
#define TRYBOOT_SHA_PATH      VOL "/tryboot.sha"
#define OLD_KERNEL_PATH       VOL "/kernel_2712.old"
#define TRYBOOT_TXT_PATH      VOL "/tryboot.txt"
#define ARMSTUB_PATH          VOL "/armstub8-2712.bin"
#define AUTOBOOT_TXT_PATH     VOL "/autoboot.txt"

/* The test kernel mounts /mnt/files at boot (main.c). We piggy-back
 * on that mount rather than building a second one — vfs_mount
 * would reject the duplicate path. The test owns only the source
 * file lifecycle: create on setup, delete on teardown. */
static struct lfs_mount *g_files_mnt;

/* Single shared payload buffer — content is deterministic (byte i =
 * i & 0xFF) so the SHA-256 below is fixed and can be pinned in
 * test_stage_writes_correct_sha256. */
static uint8_t source_payload[SOURCE_PAYLOAD_SIZE];

/* SHA-256 of `source_payload` as initialized by build_source_payload().
 * Computed once at suite setup and reused across tests that verify
 * the sidecar matches. */
static char expected_sha_hex[SHA256_HEX_LEN + 1];

static BYTE mkfs_work[4096];

/* ---- helpers ---- */

static void build_source_payload(void)
{
    for (size_t i = 0; i < SOURCE_PAYLOAD_SIZE; i++) {
        source_payload[i] = (uint8_t)(i & 0xFFu);
    }
    uint8_t digest[SHA256_DIGEST_LEN];
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, source_payload, SOURCE_PAYLOAD_SIZE);
    sha256_final(&ctx, digest);
    sha256_bytes_to_hex(digest, expected_sha_hex);
}

static bool sdhci_available(void)
{
    struct blkdev *d = sdhci_create_qemu_pci("kc_probe");
    if (!d) return false;
    sdhci_destroy(d);
    return true;
}

/*
 * Locate the boot-time /mnt/files LittleFS mount (set up by main.c)
 * and write the source payload into it. Tears down only the file,
 * not the mount.
 */
static void setup_source_vfs(void)
{
    const char *subpath = NULL;
    g_files_mnt = (struct lfs_mount *)vfs_get_mount_ctx("/mnt/files", &subpath);
    TEST_ASSERT_NOT_NULL_MESSAGE(g_files_mnt,
                                 "/mnt/files not mounted — main.c boot path missing?");

    /* Write the test payload. CREATE_ALWAYS pattern via TRUNC. */
    int fh = littlefs_file_open(g_files_mnt, SOURCE_LFS_PATH,
                                 LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    TEST_ASSERT_TRUE(fh >= 0);
    int written = littlefs_file_write(g_files_mnt, fh,
                                       source_payload, SOURCE_PAYLOAD_SIZE);
    TEST_ASSERT_EQUAL_INT((int)SOURCE_PAYLOAD_SIZE, written);
    littlefs_file_close(g_files_mnt, fh);
}

static void teardown_source_vfs(void)
{
    if (!g_files_mnt) return;
    /* Best-effort delete — the file may already be gone if a
     * previous test cleaned up. */
    int fh = littlefs_file_open(g_files_mnt, SOURCE_LFS_PATH, LFS_O_RDONLY);
    if (fh >= 0) {
        littlefs_file_close(g_files_mnt, fh);
        /* No littlefs_remove_path in tree; leave the file. The boot
         * /mnt/files is small but the next test will TRUNC it
         * anyway. */
    }
    g_files_mnt = NULL;
}

/*
 * (Re-)format the SDHCI-backed FAT32 partition 1. Required because
 * the QEMU sd-card image persists across tests in the same run, so
 * each test starts from a clean known state. Also drops any
 * production blkdev that an earlier test's `kernel ...` subcommand
 * pinned in boot_media's keep-alive cache (kernel_cmd.c routes
 * through boot_media_acquire/release, see #371 sub-task 5) so each
 * test gets a fresh acquire path rather than inheriting a cached
 * dev that aliases this fixture's `kc_format` blkdev.
 */
static void format_boot_partition(void)
{
    boot_media_test_clear_production_cache();
    struct blkdev *dev = sdhci_create_qemu_pci("kc_format");
    TEST_ASSERT_NOT_NULL(dev);
    /* Detach any prior FatFs binding before claiming the disk. */
    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    fatfs_disk_attach(dev);

    LBA_t plist[] = { 100, 0, 0, 0 };
    FRESULT res = f_fdisk(0, plist, mkfs_work);
    TEST_ASSERT_EQUAL_INT(FR_OK, res);

    MKFS_PARM opt = { .fmt = FM_FAT32, .n_fat = 1, };
    res = f_mkfs(VOL, &opt, mkfs_work, sizeof(mkfs_work));
    TEST_ASSERT_EQUAL_INT(FR_OK, res);

    /* Pre-populate kernel_2712.img so `kernel status` has a non-trivial
     * "active kernel" line and `kernel promote` has a real overwrite
     * target. Content is unrelated to the staged payload. */
    static FATFS fs;
    res = f_mount(&fs, VOL, 1);
    TEST_ASSERT_EQUAL_INT(FR_OK, res);
    FIL fp;
    res = f_open(&fp, KERNEL_IMG_PATH, FA_WRITE | FA_CREATE_ALWAYS);
    TEST_ASSERT_EQUAL_INT(FR_OK, res);
    static const char active_marker[] =
        "ACTIVE-KERNEL-PRE-EXISTING-CONTENT-DO-NOT-MISTAKE-FOR-STAGED";
    UINT n;
    f_write(&fp, active_marker, sizeof(active_marker), &n);
    f_close(&fp);

    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    sdhci_destroy(dev);
}

/*
 * Inspect the FAT partition after `kernel ...` ran. Caller passes
 * a function that takes a mounted state. Caller-side fn does the
 * checks; this wrapper handles the mount/unmount boilerplate.
 */
typedef void (*fat_inspect_fn)(FATFS *fs);

static void inspect_boot_partition(fat_inspect_fn fn)
{
    struct blkdev *dev = sdhci_create_qemu_pci("kc_inspect");
    TEST_ASSERT_NOT_NULL(dev);
    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    fatfs_disk_attach(dev);
    static FATFS fs;
    FRESULT res = f_mount(&fs, VOL, 1);
    TEST_ASSERT_EQUAL_INT(FR_OK, res);

    fn(&fs);

    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    sdhci_destroy(dev);
}

/* ---- Inspectors used by tests ---- */

static void check_staged(FATFS *fs)
{
    (void)fs;
    FILINFO fno;
    /* tryboot.img exists and matches payload size. */
    TEST_ASSERT_EQUAL_INT(FR_OK, f_stat(TRYBOOT_IMG_PATH, &fno));
    TEST_ASSERT_EQUAL_UINT32(SOURCE_PAYLOAD_SIZE, fno.fsize);
    /* tryboot.sha exists and matches SHA-256 of payload. */
    FIL sha_fp;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&sha_fp, TRYBOOT_SHA_PATH, FA_READ));
    char hex_buf[SHA256_HEX_LEN + 4];
    UINT got = 0;
    f_read(&sha_fp, hex_buf, sizeof(hex_buf) - 1, &got);
    f_close(&sha_fp);
    /* Strip trailing newline for compare. */
    if (got > 0 && hex_buf[got - 1] == '\n') got--;
    hex_buf[got] = '\0';
    TEST_ASSERT_EQUAL_STRING(expected_sha_hex, hex_buf);

    /* Read back tryboot.img content and compare to payload. */
    FIL img_fp;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&img_fp, TRYBOOT_IMG_PATH, FA_READ));
    static uint8_t verify[SOURCE_PAYLOAD_SIZE];
    UINT igot = 0;
    f_read(&img_fp, verify, SOURCE_PAYLOAD_SIZE, &igot);
    f_close(&img_fp);
    TEST_ASSERT_EQUAL_UINT32(SOURCE_PAYLOAD_SIZE, igot);
    TEST_ASSERT_EQUAL_MEMORY(source_payload, verify, SOURCE_PAYLOAD_SIZE);
}

static void check_empty_after_rollback(FATFS *fs)
{
    (void)fs;
    FILINFO fno;
    TEST_ASSERT_EQUAL_INT(FR_NO_FILE, f_stat(TRYBOOT_IMG_PATH, &fno));
    TEST_ASSERT_EQUAL_INT(FR_NO_FILE, f_stat(TRYBOOT_SHA_PATH, &fno));
}

static void check_promoted(FATFS *fs)
{
    (void)fs;
    FILINFO fno;
    TEST_ASSERT_EQUAL_INT(FR_NO_FILE, f_stat(TRYBOOT_IMG_PATH, &fno));
    TEST_ASSERT_EQUAL_INT(FR_NO_FILE, f_stat(TRYBOOT_SHA_PATH, &fno));
    /* kernel_2712.img is now the staged content. */
    TEST_ASSERT_EQUAL_INT(FR_OK, f_stat(KERNEL_IMG_PATH, &fno));
    TEST_ASSERT_EQUAL_UINT32(SOURCE_PAYLOAD_SIZE, fno.fsize);

    FIL fp;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, KERNEL_IMG_PATH, FA_READ));
    static uint8_t verify[SOURCE_PAYLOAD_SIZE];
    UINT got = 0;
    f_read(&fp, verify, SOURCE_PAYLOAD_SIZE, &got);
    f_close(&fp);
    TEST_ASSERT_EQUAL_UINT32(SOURCE_PAYLOAD_SIZE, got);
    TEST_ASSERT_EQUAL_MEMORY(source_payload, verify, SOURCE_PAYLOAD_SIZE);
}

/* ---- Tests ---- */

static void test_status_runs_without_card_or_stage(void)
{
    /* `kernel status` must succeed even if no SDHCI controller is
     * available (unrelated platforms shouldn't error out). The
     * QEMU virt build with sdhci-pci has a controller, but it may
     * be unformatted at this point — status reports that gracefully.
     *
     * Returns 0 in BOTH cases: when the boot volume mounts and the
     * staged-image / active-kernel info gets reported, AND when
     * the volume is unavailable (which is the steady state on
     * Jetson and any platform without an SD-backed boot path).
     * The status query's job is to report state — reporting
     * "unavailable" is success, not failure. Pre-fix this returned
     * -1 in the unavailable case, which the shell rendered as
     * "Command returned error: -1" right after a successful
     * informational print, confusing operators. */
    int rc = shell_execute("kernel status");
    TEST_ASSERT_EQUAL_INT(0, rc);
}

static void test_stage_writes_image_and_sha_sidecar(void)
{
    if (!sdhci_available()) {
        TEST_IGNORE_MESSAGE("sdhci-pci not present — skipping");
    }
    setup_source_vfs();
    format_boot_partition();

    int rc = shell_execute("kernel stage " SOURCE_VFS_PATH);
    TEST_ASSERT_EQUAL_INT(0, rc);

    inspect_boot_partition(check_staged);
    teardown_source_vfs();
}

static void test_stage_rejects_missing_source(void)
{
    if (!sdhci_available()) {
        TEST_IGNORE_MESSAGE("sdhci-pci not present — skipping");
    }
    format_boot_partition();
    int rc = shell_execute("kernel stage /mnt/files/does-not-exist.img");
    TEST_ASSERT_TRUE(rc != 0);
}

static void test_promote_renames_tryboot_to_kernel(void)
{
    if (!sdhci_available()) {
        TEST_IGNORE_MESSAGE("sdhci-pci not present — skipping");
    }
    setup_source_vfs();
    format_boot_partition();

    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel stage " SOURCE_VFS_PATH));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel promote"));

    inspect_boot_partition(check_promoted);
    teardown_source_vfs();
}

static void test_promote_without_stage_fails(void)
{
    if (!sdhci_available()) {
        TEST_IGNORE_MESSAGE("sdhci-pci not present — skipping");
    }
    format_boot_partition();
    /* No stage. */
    int rc = shell_execute("kernel promote");
    TEST_ASSERT_TRUE(rc != 0);
}

static void test_rollback_clears_staged_state(void)
{
    if (!sdhci_available()) {
        TEST_IGNORE_MESSAGE("sdhci-pci not present — skipping");
    }
    setup_source_vfs();
    format_boot_partition();

    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel stage " SOURCE_VFS_PATH));
    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel rollback"));

    inspect_boot_partition(check_empty_after_rollback);
    teardown_source_vfs();
}

static void test_rollback_when_empty_is_idempotent(void)
{
    if (!sdhci_available()) {
        TEST_IGNORE_MESSAGE("sdhci-pci not present — skipping");
    }
    format_boot_partition();
    int rc = shell_execute("kernel rollback");
    TEST_ASSERT_EQUAL_INT(0, rc);   /* succeeds even with nothing to clear */

    inspect_boot_partition(check_empty_after_rollback);
}

static void test_full_lifecycle_stage_promote_stage_rollback(void)
{
    /* End-to-end: stage→promote (becomes the new active kernel) →
     * stage again (different file? same payload here, but the
     * pipeline is the same) → rollback (clears the second stage,
     * leaving the promoted kernel in place). */
    if (!sdhci_available()) {
        TEST_IGNORE_MESSAGE("sdhci-pci not present — skipping");
    }
    setup_source_vfs();
    format_boot_partition();

    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel stage " SOURCE_VFS_PATH));
    inspect_boot_partition(check_staged);

    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel promote"));
    inspect_boot_partition(check_promoted);

    /* Re-stage on top of a promoted state. */
    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel stage " SOURCE_VFS_PATH));
    inspect_boot_partition(check_staged);

    /* Rollback the second stage; promoted kernel still wins. */
    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel rollback"));

    inspect_boot_partition(check_promoted);

    teardown_source_vfs();
}

static void test_unknown_subcommand_rejected(void)
{
    int rc = shell_execute("kernel garbage");
    TEST_ASSERT_TRUE(rc != 0);
}

static void test_no_subcommand_rejected(void)
{
    int rc = shell_execute("kernel");
    TEST_ASSERT_TRUE(rc != 0);
}

/* ---- Power cut during `kernel promote` (#1552) ----
 *
 * Runs the real command against a RAM-backed card that logs every
 * 512-byte block write with the block's previous contents. Undoing the
 * log from the last write back to write N gives exactly the card a power
 * cut after write N leaves behind, including the cuts between FatFs's own
 * directory, FAT and FSINFO updates. The log is a stack, so a follow-up
 * command can run on a cut card and be undone too.
 *
 * Writes are also grouped by the sync that follows them. The reordering
 * tests cut the power inside a group and let each of its blocks land or
 * not, whatever the order of the writes, as a card that buffers writes
 * until a sync could do.
 *
 * Not modelled: a card that damages blocks it was not writing, or that
 * leaves the block being written half old and half new. */

#define PC_BLOCK              512u
#define PC_BLOCK_COUNT        (48u * 1024u * 1024u / PC_BLOCK)  /* FAT32 minimum, see test_fat32.c */
#define PC_LOG_MAX            2048u
#define PC_IMAGE_SIZE         (80u * 1024u)   /* chain spans two FAT sectors at 512 B clusters */
#define PC_DIR_ALIGNMENTS     16u             /* directory entries per 512-byte sector */
#define PC_ALIGN_HALF         2u              /* alignment step of the slower sweeps, */
#define PC_ALIGN_FEW          4u              /* to keep `make test` well below its timeout */
#define PC_NO_FAIL            UINT32_MAX
#define PC_SYNC_MAX           64u
#define PC_GROUP_BLOCKS_MAX   256u
#define PC_RANDOM_LANDINGS    16u             /* per group too big to enumerate */

struct pc_log_entry {
    uint32_t block;
    uint8_t  before[PC_BLOCK];
    uint8_t  after[PC_BLOCK];
};

static struct {
    struct blkdev        dev;         /* what boot_media hands out */
    struct blkdev       *ram;         /* backing store */
    struct pc_log_entry *log;
    size_t               log_pages;
    uint32_t             writes;      /* log depth */
    uint32_t             fail_at;     /* log depth at which one write fails */
    uint32_t             bad_block;   /* every read of this block fails */
    bool                 sync_fails;
    bool                 overflow;
    bool                 ready;       /* card built; a failed assert only
                                       * returns from the helper it is in */
    uint32_t             start;       /* log depth of the populated card */
    unsigned             bad;         /* cut points with no whole kernel */
    uint32_t             settled;     /* writes before this are on the card */
    uint32_t             sync_at[PC_SYNC_MAX];   /* log depth at each sync */
    uint32_t             syncs;
} g_pc;

static int pc_read(struct blkdev *dev, uint32_t block, uint32_t off,
                   void *buffer, uint32_t size)
{
    (void)dev;
    if (g_pc.bad_block >= block && g_pc.bad_block - block < size / PC_BLOCK) {
        return BLKDEV_ERR_IO;
    }
    return g_pc.ram->ops->read(g_pc.ram, block, off, buffer, size);
}

static int pc_prog(struct blkdev *dev, uint32_t block, uint32_t off,
                   const void *buffer, uint32_t size)
{
    (void)dev;
    if (off != 0 || (size % PC_BLOCK) != 0) {
        return BLKDEV_ERR_INVAL;
    }
    for (uint32_t i = 0; i < size / PC_BLOCK; i++) {
        if (g_pc.writes == g_pc.fail_at) {
            g_pc.fail_at = PC_NO_FAIL;
            return BLKDEV_ERR_IO;
        }
        if (g_pc.writes >= PC_LOG_MAX) {
            g_pc.overflow = true;
            return BLKDEV_ERR_IO;
        }
        struct pc_log_entry *e = &g_pc.log[g_pc.writes];
        e->block = block + i;
        memcpy(e->after, (const uint8_t *)buffer + i * PC_BLOCK, PC_BLOCK);
        int rc = g_pc.ram->ops->read(g_pc.ram, e->block, 0, e->before, PC_BLOCK);
        if (rc != BLKDEV_OK) {
            return rc;
        }
        rc = g_pc.ram->ops->prog(g_pc.ram, e->block, 0,
                                 e->after, PC_BLOCK);
        if (rc != BLKDEV_OK) {
            return rc;
        }
        g_pc.writes++;
    }
    return BLKDEV_OK;
}

static int pc_sync(struct blkdev *dev)
{
    (void)dev;
    if (g_pc.sync_fails) {
        return BLKDEV_ERR_IO;
    }
    if (g_pc.syncs < PC_SYNC_MAX) {
        g_pc.sync_at[g_pc.syncs++] = g_pc.writes;
    }
    return BLKDEV_OK;
}

static const struct blkdev_ops pc_ops = {
    .read = pc_read, .prog = pc_prog, .sync = pc_sync,
};

/* Put the card back to the state it had after `depth` logged writes. */
static void pc_undo_to(uint32_t depth)
{
    while (g_pc.writes > depth) {
        struct pc_log_entry *e = &g_pc.log[--g_pc.writes];
        TEST_ASSERT_EQUAL_INT(BLKDEV_OK,
            g_pc.ram->ops->prog(g_pc.ram, e->block, 0, e->before, PC_BLOCK));
    }
}

/* Image contents: `which` 0 is the kernel on the card, 1 the staged one,
 * 2 the file that `kernel stage` copies from /mnt/files. */
static void pc_image_chunk(int which, uint32_t chunk, uint8_t *buf)
{
    if (which == 2) {
        memcpy(buf, source_payload + chunk * PC_BLOCK, PC_BLOCK);
        return;
    }
    for (uint32_t i = 0; i < PC_BLOCK; i++) {
        buf[i] = (uint8_t)(i + chunk * 7u + (which ? 0x80u : 0u));
    }
}

static void pc_write_image(const char *path, int which)
{
    static uint8_t buf[PC_BLOCK];
    static FIL fp;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, path, FA_WRITE | FA_CREATE_ALWAYS));
    for (uint32_t c = 0; c < PC_IMAGE_SIZE / PC_BLOCK; c++) {
        UINT n = 0;
        pc_image_chunk(which, c, buf);
        TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, buf, PC_BLOCK, &n));
        TEST_ASSERT_EQUAL_UINT32(PC_BLOCK, n);
    }
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

static bool pc_file_holds_image(const char *path, int which, uint32_t skip)
{
    static uint8_t want[PC_BLOCK], got[PC_BLOCK];
    static FIL fp;
    if (f_open(&fp, path, FA_READ) != FR_OK) {
        return false;
    }
    uint32_t size = which == 2 ? SOURCE_PAYLOAD_SIZE : PC_IMAGE_SIZE;
    bool ok = f_size(&fp) == size + skip && f_lseek(&fp, skip) == FR_OK;
    for (uint32_t c = 0; ok && c < size / PC_BLOCK; c++) {
        UINT n = 0;
        pc_image_chunk(which, c, want);
        ok = f_read(&fp, got, PC_BLOCK, &n) == FR_OK && n == PC_BLOCK &&
             memcmp(got, want, PC_BLOCK) == 0;
    }
    f_close(&fp);
    return ok;
}

static bool pc_file_is_image(const char *path, int which)
{
    return pc_file_holds_image(path, which, 0);
}

/* Which whole image a plain power-on would load, or -1 for none. The
 * card's config.txt has `kernel=kernel_2712.img` (deploy/pi5/config.txt),
 * so that is the only name that counts. */
static int pc_kernel_on_card(void)
{
    static FATFS fs;
    int found = -1;
    fatfs_disk_attach(&g_pc.dev);
    if (f_mount(&fs, VOL, 1) == FR_OK) {
        for (int which = 0; which < 3 && found < 0; which++) {
            if (pc_file_is_image(KERNEL_IMG_PATH, which)) {
                found = which;
            }
        }
    }
    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    return found;
}

static bool pc_card_boots(void)
{
    return pc_kernel_on_card() >= 0;
}

static void pc_card_create(void)
{
    g_pc.log_pages = (PC_LOG_MAX * sizeof(struct pc_log_entry) + PAGE_SIZE - 1)
                     / PAGE_SIZE;
    g_pc.ready = false;
    g_pc.log = pmm_alloc_pages(g_pc.log_pages);
    g_pc.ram = ramdisk_create("kc_powercut", PC_BLOCK, PC_BLOCK_COUNT);
    TEST_ASSERT_NOT_NULL(g_pc.log);
    TEST_ASSERT_NOT_NULL(g_pc.ram);

    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    fatfs_disk_attach(g_pc.ram);   /* formatting is not logged */
    LBA_t plist[] = { 100, 0, 0, 0 };
    TEST_ASSERT_EQUAL_INT(FR_OK, f_fdisk(0, plist, mkfs_work));
    MKFS_PARM opt = { .fmt = FM_FAT32, .n_fat = 2, .au_size = PC_BLOCK };
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkfs(VOL, &opt, mkfs_work, sizeof(mkfs_work)));
    fatfs_disk_detach();

    g_pc.dev = *g_pc.ram;
    g_pc.dev.ops = &pc_ops;
    g_pc.writes = 0;
    g_pc.fail_at = PC_NO_FAIL;
    g_pc.bad_block = PC_NO_FAIL;
    g_pc.sync_fails = false;
    g_pc.overflow = false;
    boot_media_test_set_device(&g_pc.dev);
    g_pc.ready = true;
}

static void pc_card_destroy(void)
{
    boot_media_test_clear_device();
    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    ramdisk_destroy(g_pc.ram);
    if (g_pc.log) {
        pmm_free_pages(g_pc.log, g_pc.log_pages);
    }
    g_pc.ram = NULL;
    g_pc.log = NULL;
}

/* A card with an active kernel and a staged one. `pads` one-entry files
 * come first, so that over 16 values the names land on every alignment
 * in a directory sector: whether a directory update is one block write
 * or two depends on it. Sets g_pc.start, and g_pc.ready on success. */
static void pc_card_populate(unsigned pads)
{
    static FATFS fs;
    static FIL fp;
    g_pc.ready = false;
    pc_undo_to(0);
    fatfs_disk_attach(&g_pc.dev);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, VOL, 1));
    for (unsigned i = 0; i < pads; i++) {
        char name[] = VOL "/PAD0";
        name[sizeof(name) - 2] = (char)('A' + i);
        TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, name, FA_WRITE | FA_CREATE_ALWAYS));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
    }
    pc_write_image(KERNEL_IMG_PATH, 0);
    g_pc.settled = g_pc.writes;
    pc_write_image(TRYBOOT_IMG_PATH, 1);

    /* The sidecar `kernel stage` writes: SHA-256 in hex plus newline. */
    static uint8_t buf[PC_BLOCK];
    struct sha256_ctx ctx;
    uint8_t digest[SHA256_DIGEST_LEN];
    char hex[SHA256_HEX_LEN + 2];
    sha256_init(&ctx);
    for (uint32_t c = 0; c < PC_IMAGE_SIZE / PC_BLOCK; c++) {
        pc_image_chunk(1, c, buf);
        sha256_update(&ctx, buf, PC_BLOCK);
    }
    sha256_final(&ctx, digest);
    sha256_bytes_to_hex(digest, hex);
    hex[SHA256_HEX_LEN] = '\n';
    UINT n = 0;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, TRYBOOT_SHA_PATH, FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, hex, SHA256_HEX_LEN + 1, &n));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    TEST_ASSERT_FALSE(g_pc.overflow);
    TEST_ASSERT_TRUE(pc_card_boots());
    g_pc.start = g_pc.writes;
    g_pc.ready = true;
}

/* Cut the power after every block write of one promote, for every
 * directory alignment (every second one with a follow-up). `followup` (may be NULL) is a command the operator
 * could run on a card that still booted after the cut. Counts in
 * g_pc.bad the cut points that leave no whole kernel. */
static void pc_promote_cut_sweep(const char *followup)
{
    g_pc.bad = 0;
    for (unsigned pads = followup ? 1 : 0; pads < PC_DIR_ALIGNMENTS;
         pads += followup ? PC_ALIGN_HALF : 1u) {
        pc_card_populate(pads);
        TEST_ASSERT_TRUE(g_pc.ready);
        uint32_t start = g_pc.start;
        TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel promote"));
        uint32_t total = g_pc.writes - start;
        TEST_ASSERT_TRUE(total > 0);
        unsigned bad = 0;
        uint32_t first = 0, last = 0;
        for (uint32_t n = total + 1; n-- > 0; ) {
            pc_undo_to(start + n);
            if (followup) {
                if (!pc_card_boots()) {
                    continue;          /* counted by the plain sweep */
                }
                (void)shell_execute(followup);   /* may refuse; the card must boot */
            }
            if (!pc_card_boots()) {
                first = n;
                if (bad++ == 0) {
                    last = n;
                }
            }
        }
        TEST_ASSERT_FALSE(g_pc.overflow);
        if (bad) {
            uart_printf("  promote power cut%s%s: dir alignment %u, %u block "
                        "writes: no whole kernel_2712.img in %u cut(s), "
                        "after write %u..%u\n",
                        followup ? " + " : "", followup ? followup : "",
                        pads, (unsigned)total, bad,
                        (unsigned)first, (unsigned)last);
        }
        g_pc.bad += bad;
    }
}

static void pc_sweep_test(const char *followup)
{
    pc_card_create();
    if (g_pc.ready) {
        pc_promote_cut_sweep(followup);
    }
    pc_card_destroy();
    TEST_ASSERT_EQUAL_UINT32(0, g_pc.bad);   /* cuts with no whole kernel */
}

static void test_promote_power_cut_keeps_a_whole_kernel(void)
{
    pc_sweep_test(NULL);
}

/* A cut can leave kernel_2712.img and tryboot.img naming the same
 * clusters. The card boots, but freeing one name frees the other's
 * data. */
static void test_rollback_after_promote_power_cut_keeps_kernel(void)
{
    pc_sweep_test("kernel rollback");
}

static void test_promote_after_promote_power_cut_keeps_kernel(void)
{
    pc_sweep_test("kernel promote");
}

/* One failed block write, at every position, with the card working again
 * afterwards. */
static void pc_promote_write_error_sweep(void)
{
    g_pc.bad = 0;
    for (unsigned pads = 1; pads < PC_DIR_ALIGNMENTS; pads += PC_ALIGN_HALF) {
        pc_card_populate(pads);
        TEST_ASSERT_TRUE(g_pc.ready);
        for (uint32_t n = 0; ; n++) {
            pc_undo_to(g_pc.start);
            g_pc.fail_at = g_pc.start + n;
            int rc = shell_execute("kernel promote");
            bool hit = g_pc.fail_at == PC_NO_FAIL;
            g_pc.fail_at = PC_NO_FAIL;
            TEST_ASSERT_TRUE(rc != 0 || pc_kernel_on_card() == 1);
            if (!hit) {
                TEST_ASSERT_EQUAL_INT(0, rc);
                TEST_ASSERT_TRUE(n > 0);
                break;                 /* promote makes fewer writes */
            }
            if (!pc_card_boots()) {
                uart_printf("  promote write error: dir alignment %u, write "
                            "%u failed: no whole kernel_2712.img\n",
                            pads, (unsigned)n + 1);
                g_pc.bad++;
            }
        }
    }
    TEST_ASSERT_FALSE(g_pc.overflow);
}

static void test_promote_write_error_keeps_a_whole_kernel(void)
{
    pc_card_create();
    if (g_pc.ready) {
        pc_promote_write_error_sweep();
    }
    pc_card_destroy();
    TEST_ASSERT_EQUAL_UINT32(0, g_pc.bad);
}

/* ---- Writes that land in any order until a sync ---- */

static void pc_raw_write(uint32_t block, const uint8_t *data)
{
    (void)g_pc.ram->ops->prog(g_pc.ram, block, 0, data, PC_BLOCK);
}

static uint32_t pc_random(void)
{
    static uint32_t x = 0x1552u;       /* fixed seed: failures repeat */
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

/* The power is cut while log entries [from, to) are unsynced. Try the
 * ways they can have landed: every block keeps its old contents or gets
 * any one of the versions written to it. All combinations if there are
 * few, else random ones, plus, with `singles`, each block missing alone
 * and each landing alone. `followup` as in pc_promote_cut_sweep(). */
static void pc_try_landings(uint32_t from, uint32_t to, uint32_t end,
                            bool singles, const char *followup)
{
    static uint32_t blocks[PC_GROUP_BLOCKS_MAX];
    static uint8_t versions[PC_GROUP_BLOCKS_MAX], pick[PC_GROUP_BLOCKS_MAX];
    uint32_t n = 0;

    for (uint32_t i = from; i < to; i++) {
        uint32_t b = 0;
        while (b < n && blocks[b] != g_pc.log[i].block) {
            b++;
        }
        if (b == n) {
            TEST_ASSERT_TRUE(n < PC_GROUP_BLOCKS_MAX);
            blocks[n] = g_pc.log[i].block;
            versions[n++] = 0;
        }
        versions[b]++;
    }
    uint32_t all = 1;
    for (uint32_t b = 0; b < n && all <= 512u; b++) {
        all *= versions[b] + 1u;
    }
    bool enumerate = all <= 512u;
    uint32_t single = singles ? n : 0;
    uint32_t tries = enumerate ? all : 2u * single + PC_RANDOM_LANDINGS;

    for (uint32_t t = 0; t < tries; t++) {
        uint32_t code = t;
        for (uint32_t b = 0; b < n; b++) {
            if (enumerate) {
                pick[b] = (uint8_t)(code % (versions[b] + 1u));
                code /= versions[b] + 1u;
            } else if (t < single) {
                pick[b] = b == t ? 0 : versions[b];
            } else if (t < 2u * single) {
                pick[b] = b == t - single ? versions[b] : 0;
            } else {
                pick[b] = (uint8_t)(pc_random() % (versions[b] + 1u));
            }
        }
        /* The card is at `from`: put the picked version of each block on it. */
        for (uint32_t b = 0; b < n; b++) {
            unsigned seen = 0;
            for (uint32_t i = from; i < to; i++) {
                if (g_pc.log[i].block == blocks[b] && ++seen == pick[b]) {
                    pc_raw_write(blocks[b], g_pc.log[i].after);
                }
            }
        }
        bool ok = pc_card_boots();
        if (ok && followup) {
            g_pc.writes = end;         /* log it above the promote's writes */
            (void)shell_execute(followup);
            ok = pc_card_boots();
            pc_undo_to(end);
        }
        if (!ok) {
            g_pc.bad++;
        }
        /* Back to `from`: the first `before` of each block. */
        for (uint32_t i = to; i-- > from; ) {
            pc_raw_write(g_pc.log[i].block, g_pc.log[i].before);
        }
        g_pc.writes = from;
    }
}

/* Every group of one promote, for every second directory alignment
 * (every fourth with a follow-up). The first
 * group reaches back to the staging of the new image, as if `kernel
 * stage` had not synced: only promote's own first sync settles it. */
static void pc_reorder_sweep(const char *followup)
{
    g_pc.bad = 0;
    for (unsigned pads = 1; pads < PC_DIR_ALIGNMENTS;
         pads += followup ? PC_ALIGN_FEW : PC_ALIGN_HALF) {
        pc_card_populate(pads);
        TEST_ASSERT_TRUE(g_pc.ready);
        g_pc.syncs = 0;
        TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel promote"));
        uint32_t end = g_pc.writes, syncs = g_pc.syncs, to = end;
        TEST_ASSERT_TRUE(syncs > 0 && syncs < PC_SYNC_MAX);
        unsigned bad_before = g_pc.bad;

        /* Newest group first, undoing as it goes. */
        for (uint32_t s = syncs + 1; s-- > 0; ) {
            uint32_t from = s > 0 ? g_pc.sync_at[s - 1] : g_pc.settled;
            if (from < to) {
                pc_undo_to(from);
                pc_try_landings(from, to, end, pads == 13 && !followup,
                                followup);
                to = from;
            }
        }
        TEST_ASSERT_EQUAL_UINT32(g_pc.settled, to);
        TEST_ASSERT_FALSE(g_pc.overflow);
        if (g_pc.bad != bad_before) {
            uart_printf("  promote with reordered writes%s%s: dir alignment "
                        "%u: no whole kernel_2712.img in %u case(s)\n",
                        followup ? " + " : "", followup ? followup : "",
                        pads, g_pc.bad - bad_before);
        }
    }
}

static void pc_reorder_test(const char *followup)
{
    pc_card_create();
    if (g_pc.ready) {
        pc_reorder_sweep(followup);
    }
    pc_card_destroy();
    TEST_ASSERT_EQUAL_UINT32(0, g_pc.bad);
}

static void test_promote_reordered_writes_keep_a_whole_kernel(void)
{
    pc_reorder_test(NULL);
}

static void test_rollback_after_reordered_promote_keeps_kernel(void)
{
    pc_reorder_test("kernel rollback");
}

static void test_promote_after_reordered_promote_keeps_kernel(void)
{
    pc_reorder_test("kernel promote");
}

static void test_stage_after_promote_power_cut_keeps_kernel(void)
{
    setup_source_vfs();
    pc_sweep_test("kernel stage " SOURCE_VFS_PATH);
    teardown_source_vfs();
}

/* ---- What promote leaves, and what it refuses ---- */

/* Clusters marked used in the first FAT copy. */
static uint32_t pc_used_clusters(const FATFS *fs)
{
    static uint8_t sector[PC_BLOCK];
    uint32_t used = 0;
    for (uint32_t c = 2; c < fs->n_fatent; c++) {
        if (c == 2 || c % 128u == 0) {
            (void)disk_read(0, sector, fs->fatbase + c / 128u, 1);
        }
        const uint8_t *e = sector + (c % 128u) * 4u;
        if (e[0] | e[1] | e[2] | (e[3] & 0x0Fu)) {
            used++;
        }
    }
    return used;
}

/* A finished promote frees the old kernel: one image's clusters plus the
 * root directory's stay in use, and no other name is left. */
static void pc_check_finished_promote(void)
{
    static FATFS fs;
    FILINFO fno;
    fatfs_disk_attach(&g_pc.dev);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, VOL, 1));
    TEST_ASSERT_TRUE(pc_file_is_image(KERNEL_IMG_PATH, 1));
    TEST_ASSERT_EQUAL_INT(FR_NO_FILE, f_stat(TRYBOOT_IMG_PATH, &fno));
    TEST_ASSERT_EQUAL_INT(FR_NO_FILE, f_stat(TRYBOOT_SHA_PATH, &fno));
    TEST_ASSERT_EQUAL_INT(FR_NO_FILE, f_stat(OLD_KERNEL_PATH, &fno));
    uint32_t used = pc_used_clusters(&fs);
    uint32_t image = PC_IMAGE_SIZE / PC_BLOCK;
    TEST_ASSERT_TRUE(used > image && used <= image + 3u);
}

static void test_promote_frees_the_old_kernel(void)
{
    pc_card_create();
    for (unsigned pads = 0; g_pc.ready && pads < PC_DIR_ALIGNMENTS; pads++) {
        pc_card_populate(pads);
        if (g_pc.ready) {
            (void)shell_execute("kernel promote");
            pc_check_finished_promote();
            f_mount(NULL, VOL, 0);
            fatfs_disk_detach();
        }
    }
    pc_card_destroy();
}

typedef void (*pc_damage_fn)(FATFS *fs);

static void damage_no_sidecar(FATFS *fs)
{
    (void)fs;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_unlink(TRYBOOT_SHA_PATH));
}

static void pc_overwrite(const char *path, uint32_t at, char c)
{
    static FIL fp;
    UINT n = 0;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, path, FA_WRITE | FA_OPEN_EXISTING));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_lseek(&fp, at));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, &c, 1, &n));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

static void damage_sidecar_not_hex(FATFS *fs)
{
    (void)fs;
    pc_overwrite(TRYBOOT_SHA_PATH, 5, 'x');
}

static void damage_one_image_byte(FATFS *fs)
{
    (void)fs;
    pc_overwrite(TRYBOOT_IMG_PATH, PC_IMAGE_SIZE - 1u, 0x55);
}

static void damage_truncated_image(FATFS *fs)
{
    static FIL fp;
    (void)fs;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, TRYBOOT_IMG_PATH, FA_WRITE));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_lseek(&fp, PC_IMAGE_SIZE / 2u));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_truncate(&fp));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

static void damage_empty_image(FATFS *fs)
{
    static FIL fp;
    (void)fs;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, TRYBOOT_IMG_PATH,
                                        FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

/* The second copy of the FAT loses the image's last link: the file still
 * reads back whole through the first copy. */
static void damage_second_fat(FATFS *fs)
{
    static FIL fp;
    static uint8_t sector[PC_BLOCK];
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, TRYBOOT_IMG_PATH, FA_READ));
    uint32_t last = fp.obj.sclust + PC_IMAGE_SIZE / PC_BLOCK - 1u;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
    LBA_t at = fs->fatbase + fs->fsize + last / 128u;
    TEST_ASSERT_EQUAL_INT(RES_OK, disk_read(0, sector, at, 1));
    uint8_t *e = sector + (last % 128u) * 4u;
    TEST_ASSERT_EQUAL_HEX8(0xFF, e[0]);        /* the end-of-chain mark */
    memset(e, 0, 4);
    TEST_ASSERT_EQUAL_INT(RES_OK, disk_write(0, sector, at, 1));
}

/* Promote must refuse the damaged card without writing to it. */
static void pc_refused_test(pc_damage_fn damage)
{
    static FATFS fs;
    int rc = 0, kernel = -1;
    uint32_t writes = 1;
    pc_card_create();
    if (g_pc.ready) {
        pc_card_populate(3);
    }
    if (g_pc.ready) {
        fatfs_disk_attach(&g_pc.dev);
        TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, VOL, 1));
        damage(&fs);
        f_mount(NULL, VOL, 0);
        fatfs_disk_detach();
        uint32_t start = g_pc.writes;
        rc = shell_execute("kernel promote");
        writes = g_pc.writes - start;
        kernel = pc_kernel_on_card();
    }
    pc_card_destroy();
    TEST_ASSERT_TRUE(rc != 0);
    TEST_ASSERT_EQUAL_UINT32(0, writes);
    TEST_ASSERT_EQUAL_INT(0, kernel);
}

static void test_promote_refuses_missing_sidecar(void)
{
    pc_refused_test(damage_no_sidecar);
}

static void test_promote_refuses_malformed_sidecar(void)
{
    pc_refused_test(damage_sidecar_not_hex);
}

static void test_promote_refuses_image_not_matching_sidecar(void)
{
    pc_refused_test(damage_one_image_byte);
}

static void test_promote_refuses_truncated_image(void)
{
    pc_refused_test(damage_truncated_image);
}

static void test_promote_refuses_empty_image(void)
{
    pc_refused_test(damage_empty_image);
}

static void test_promote_refuses_bad_second_fat(void)
{
    pc_refused_test(damage_second_fat);
}

/* Cut the power after every block write of a `kernel stage` over an
 * older staged image, then promote what is there. */
static void pc_stage_cut_sweep(void)
{
    g_pc.bad = 0;
    pc_card_populate(0);
    TEST_ASSERT_TRUE(g_pc.ready);
    TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel stage " SOURCE_VFS_PATH));
    uint32_t total = g_pc.writes - g_pc.start;
    for (uint32_t n = total + 1; n-- > 0; ) {
        pc_undo_to(g_pc.start + n);
        int rc = shell_execute("kernel promote");
        int kernel = pc_kernel_on_card();
        /* Promoted the old or the new staged image whole, or refused. */
        if (kernel < 0 || (rc != 0 && kernel != 0)) {
            g_pc.bad++;
        }
        if (n == total) {
            TEST_ASSERT_EQUAL_INT(0, rc);
            TEST_ASSERT_EQUAL_INT(2, kernel);
        }
    }
    TEST_ASSERT_FALSE(g_pc.overflow);
}

static void test_promote_after_stage_power_cut_keeps_a_whole_kernel(void)
{
    setup_source_vfs();
    pc_card_create();
    if (g_pc.ready) {
        pc_stage_cut_sweep();
    }
    pc_card_destroy();
    teardown_source_vfs();
    TEST_ASSERT_EQUAL_UINT32(0, g_pc.bad);
}

/* ---- A host edits the card between the cut and the next command ----
 *
 * The usual way to deploy is to replace kernel_2712.img from another
 * system. That system frees the clusters the name points at, which a name
 * left by the cut promote may still point at too, and gives them to other
 * files. No later `kernel` command may free a cluster of such a file. */

enum pc_host_edit {
    HOST_RENAME,            /* kernel_2712.img renamed, new one copied */
    HOST_OVERWRITE,         /* kernel_2712.img replaced */
    HOST_REUSE_START,       /* ... and a file starts where it started */
    HOST_REUSE_MIDDLE,      /* ... and a file runs through all its clusters */
    HOST_EDITS
};

#define HOST_FILE             VOL "/SUB/DEEP/FILE.IMG"
#define HOST_HEAD             VOL "/SUB/DEEP/HEAD.IMG"
#define HOST_ELSEWHERE        60000u         /* free area of the test card */

static const char *const pc_host_names[HOST_EDITS] = {
    "rename", "overwrite", "overwrite, reuse start", "overwrite, reuse middle"
};

/* Link cluster `from` to `to` in both FAT copies. */
static void pc_link(const FATFS *fs, DWORD from, DWORD to)
{
    static uint8_t sector[PC_BLOCK];
    for (unsigned copy = 0; copy < 2; copy++) {
        LBA_t at = fs->fatbase + copy * fs->fsize + from / 128u;
        TEST_ASSERT_EQUAL_INT(RES_OK, disk_read(0, sector, at, 1));
        uint8_t *e = sector + (from % 128u) * 4u;
        for (unsigned i = 0; i < 4; i++) {
            e[i] = (uint8_t)(to >> (8u * i));
        }
        TEST_ASSERT_EQUAL_INT(RES_OK, disk_write(0, sector, at, 1));
    }
}

/* `*content` and `*skip` say what HOST_FILE must hold from then on. The
 * volume is mounted on `fs`. Sets g_pc.ready on success. */
static void pc_host_edit(FATFS *fs, enum pc_host_edit how, int *content,
                         uint32_t *skip)
{
    static FIL fp;
    static uint8_t block[PC_BLOCK];
    DWORD k, size, start;
    UINT n = 0;
    g_pc.ready = false;
    *skip = 0;
    *content = pc_file_is_image(KERNEL_IMG_PATH, 0) ? 0 : 1;
    TEST_ASSERT_EQUAL_INT(FR_OK, fat_entry_get(KERNEL_IMG_PATH, &k, &size));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkdir(VOL "/SUB"));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkdir(VOL "/SUB/DEEP"));
    if (how == HOST_RENAME) {
        TEST_ASSERT_EQUAL_INT(FR_OK, f_rename(KERNEL_IMG_PATH, HOST_FILE));
    } else {
        TEST_ASSERT_EQUAL_INT(FR_OK, f_unlink(KERNEL_IMG_PATH));
    }
    fs->last_clst = HOST_ELSEWHERE;
    pc_write_image(KERNEL_IMG_PATH, 0);
    if (how == HOST_REUSE_START || how == HOST_REUSE_MIDDLE) {
        fs->last_clst = k - 1u;
        *content = 1;
        pc_write_image(HOST_FILE, 1);
        TEST_ASSERT_EQUAL_INT(FR_OK, fat_entry_get(HOST_FILE, &start, &size));
        TEST_ASSERT_EQUAL_UINT32(k, start);
    }
    if (how == HOST_REUSE_MIDDLE) {
        /* Put one more cluster in front of the file's chain. */
        fs->last_clst = HOST_ELSEWHERE + 2000u;
        TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, HOST_HEAD, FA_WRITE | FA_CREATE_NEW));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, block, PC_BLOCK, &n));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
        TEST_ASSERT_EQUAL_INT(FR_OK, fat_entry_get(HOST_HEAD, &start, &size));
        TEST_ASSERT_EQUAL_INT(FR_OK, fat_entry_repoint(fs, VOL, HOST_HEAD, 0, 0));
        TEST_ASSERT_EQUAL_INT(FR_OK, f_unlink(HOST_HEAD));
        pc_link(fs, start, k);
        TEST_ASSERT_EQUAL_INT(FR_OK,
            fat_entry_repoint(fs, VOL, HOST_FILE, start, PC_IMAGE_SIZE + PC_BLOCK));
        *skip = PC_BLOCK;
    }
    if (how != HOST_OVERWRITE) {
        TEST_ASSERT_TRUE(pc_file_holds_image(HOST_FILE, *content, *skip));
    }
    g_pc.ready = true;
}

/* The file has its clusters to itself, in a sound chain. */
static bool pc_owns_clusters(FATFS *fs, const char *path)
{
    DWORD cluster, size;
    bool exclusive = false;
    return fat_entry_get(path, &cluster, &size) == FR_OK &&
           fat_chain_exclusive(fs, cluster, size, &exclusive) == FR_OK && exclusive;
}

static void pc_host_edit_sweep(const char *followup)
{
    static FATFS fs;
    static const unsigned pads[] = { 3, 13 };
    g_pc.bad = 0;
    for (unsigned p = 0; p < sizeof(pads) / sizeof(pads[0]); p++) {
        pc_card_populate(pads[p]);
        TEST_ASSERT_TRUE(g_pc.ready);
        TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel promote"));
        uint32_t total = g_pc.writes - g_pc.start;
        for (uint32_t n = total + 1; n-- > 0; ) {
            for (int how = 0; how < HOST_EDITS; how++) {
                int content = 0;
                uint32_t skip = 0;
                pc_undo_to(g_pc.start + n);
                fatfs_disk_attach(&g_pc.dev);
                TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, VOL, 1));
                pc_host_edit(&fs, (enum pc_host_edit)how, &content, &skip);
                TEST_ASSERT_TRUE(g_pc.ready);
                f_mount(NULL, VOL, 0);
                fatfs_disk_detach();

                (void)shell_execute(followup);    /* may refuse */

                fatfs_disk_attach(&g_pc.dev);
                TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, VOL, 1));
                bool kernel = (pc_file_is_image(KERNEL_IMG_PATH, 0) ||
                               pc_file_is_image(KERNEL_IMG_PATH, 1)) &&
                              pc_owns_clusters(&fs, KERNEL_IMG_PATH);
                bool file = how == HOST_OVERWRITE ||
                            pc_file_holds_image(HOST_FILE, content, skip);
                /* A name that is left may still share the file's clusters
                 * after a refused promote, so only its chain is checked. */
                DWORD cluster, size;
                if (file && how != HOST_OVERWRITE) {
                    file = fat_entry_get(HOST_FILE, &cluster, &size) == FR_OK &&
                           fat_chain_check(&fs, cluster, size) == FR_OK;
                }
                f_mount(NULL, VOL, 0);
                fatfs_disk_detach();
                if (!kernel || !file) {
                    g_pc.bad++;
                    uart_printf("  promote cut after write %u/%u + host %s + "
                                "%s: kernel %s, host's file %s\n", (unsigned)n,
                                (unsigned)total, pc_host_names[how], followup,
                                kernel ? "ok" : "DAMAGED",
                                file ? "ok" : "DAMAGED");
                }
            }
        }
        TEST_ASSERT_FALSE(g_pc.overflow);
    }
}

static void pc_host_edit_test(const char *followup)
{
    pc_card_create();
    if (g_pc.ready) {
        g_pc.bad = 1;                  /* until the sweep has started */
        pc_host_edit_sweep(followup);
    }
    bool finished = g_pc.ready;
    pc_card_destroy();
    TEST_ASSERT_TRUE(finished);
    TEST_ASSERT_EQUAL_UINT32(0, g_pc.bad);
}

static void test_rollback_after_cut_and_host_edit_frees_no_other_file(void)
{
    pc_host_edit_test("kernel rollback");
}

static void test_promote_after_cut_and_host_edit_frees_no_other_file(void)
{
    pc_host_edit_test("kernel promote");
}

static void test_stage_after_cut_and_host_edit_frees_no_other_file(void)
{
    setup_source_vfs();
    pc_host_edit_test("kernel stage " SOURCE_VFS_PATH);
    teardown_source_vfs();
}

/* ---- What the commands print ---- */

static char pc_out[2048];
static size_t pc_out_len;

static void pc_out_write(struct shell_io *io, const char *buf, size_t len)
{
    (void)io;
    for (size_t i = 0; i < len && pc_out_len < sizeof(pc_out) - 1u; i++) {
        pc_out[pc_out_len++] = buf[i];
    }
    pc_out[pc_out_len] = '\0';
}

static void pc_out_flush(struct shell_io *io)
{
    (void)io;
}

static struct shell_io *volatile pc_real_io;

/* The shell task shares the session, so it can come to read here while a
 * command sleeps. It gets its console back when the command is over; -1 would
 * end the shell. */
static int pc_out_read(struct shell_io *io)
{
    (void)io;
    while (!pc_real_io) {
        task_sleep_ms(1);
    }
    struct shell_io *real = pc_real_io;
    return real->read_char(real);
}

/* Run a command and keep its output in pc_out. */
static int pc_run_captured(const char *cmd)
{
    static struct shell_io io;
    pc_real_io = NULL;
    io.read_char = pc_out_read;
    io.write = pc_out_write;
    io.flush = pc_out_flush;
    struct shell_session *sess = shell_session_current();
    struct shell_io *saved = sess->io;
    pc_out_len = 0;
    pc_out[0] = '\0';
    sess->io = &io;
    int rc = shell_execute(cmd);
    sess->io = saved;
    pc_real_io = saved;
    return rc;
}

/* After a cut that leaves kernel_2712.old, status warns, and a promote
 * that had already switched is reported as done, never as "stage again".
 * After a rollback the warning is gone. */
static void pc_status_sweep(void)
{
    static FATFS fs;
    FILINFO fno;
    unsigned warned = 0, quiet = 0;
    for (unsigned pads = 1; pads < PC_DIR_ALIGNMENTS; pads += PC_ALIGN_FEW) {
        pc_card_populate(pads);
        TEST_ASSERT_TRUE(g_pc.ready);
        TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel promote"));
        uint32_t total = g_pc.writes - g_pc.start;
        for (uint32_t n = total + 1; n-- > 0; ) {
            uint32_t cut = g_pc.start + n;
            pc_undo_to(cut);
            fatfs_disk_attach(&g_pc.dev);
            TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, VOL, 1));
            bool left = f_stat(OLD_KERNEL_PATH, &fno) == FR_OK;
            f_mount(NULL, VOL, 0);
            fatfs_disk_detach();
            bool switched = pc_kernel_on_card() == 1;

            TEST_ASSERT_EQUAL_INT(0, pc_run_captured("kernel status"));
            TEST_ASSERT_EQUAL_UINT32(cut, g_pc.writes);
            TEST_ASSERT_EQUAL_INT(left, strstr(pc_out, "WARNING") != NULL);
            if (left) {
                warned++;
                TEST_ASSERT_NOT_NULL(strstr(pc_out, "kernel rollback"));
            } else {
                quiet++;
            }
            if (left && switched) {
                TEST_ASSERT_EQUAL_INT(0, pc_run_captured("kernel promote"));
                TEST_ASSERT_NOT_NULL(strstr(pc_out, "already switched"));
                TEST_ASSERT_NULL(strstr(pc_out, "kernel stage"));
                pc_undo_to(cut);
            }
            TEST_ASSERT_EQUAL_INT(0, shell_execute("kernel rollback"));
            TEST_ASSERT_EQUAL_INT(0, pc_run_captured("kernel status"));
            TEST_ASSERT_NULL(strstr(pc_out, "WARNING"));
        }
    }
    TEST_ASSERT_TRUE(warned > 0 && quiet > 0);
    g_pc.bad = 0;
}

static void test_status_warns_after_promote_power_cut(void)
{
    g_pc.bad = 1;
    pc_card_create();
    if (g_pc.ready) {
        pc_status_sweep();
    }
    pc_card_destroy();
    TEST_ASSERT_EQUAL_UINT32(0, g_pc.bad);
}

/* FAT16 has no owner check, so stage and promote refuse it untouched. */
static void pc_fat16_checks(void)
{
    LBA_t plist[] = { 100, 0, 0, 0 };
    MKFS_PARM opt = { .fmt = FM_FAT, .n_fat = 2, .au_size = 4u * PC_BLOCK };
    fatfs_disk_attach(g_pc.ram);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_fdisk(0, plist, mkfs_work));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mkfs(VOL, &opt, mkfs_work, sizeof(mkfs_work)));
    fatfs_disk_detach();
    pc_card_populate(0);
    TEST_ASSERT_TRUE(g_pc.ready);
    TEST_ASSERT_TRUE(pc_run_captured("kernel promote") != 0);
    TEST_ASSERT_NOT_NULL(strstr(pc_out, "not FAT32"));
    TEST_ASSERT_TRUE(pc_run_captured("kernel stage " SOURCE_VFS_PATH) != 0);
    TEST_ASSERT_NOT_NULL(strstr(pc_out, "not FAT32"));
    TEST_ASSERT_EQUAL_UINT32(g_pc.start, g_pc.writes);
    g_pc.bad = 0;
}

static void test_stage_and_promote_refuse_fat16(void)
{
    g_pc.bad = 1;
    setup_source_vfs();
    pc_card_create();
    if (g_pc.ready) {
        pc_fat16_checks();
    }
    pc_card_destroy();
    teardown_source_vfs();
    TEST_ASSERT_EQUAL_UINT32(0, g_pc.bad);
}

/* ---- `kernel activate` arms tryboot only when the boot can work (#1572) ----
 *
 * A stand-in for the Pi 5 firmware counts what activate asks of it. On a
 * board each reset here would be a boot with the files that are on the card
 * at that moment. */

#if defined(ENABLE_BOOT_TESTS)  /* the stand-in's hook exists only there */
static struct {
    uint32_t flags;         /* what the firmware holds; 1 is armed */
    int      notify_rc;
    unsigned armed, notified, resets;
} ac_fw;

static volatile uint32_t ac_clock_hz;       /* the CPU clock (#1544) */
static uint32_t ac_clock_when_armed;

static int ac_set_flags(uint32_t flags)
{
    if (flags == 1u) {
        ac_clock_when_armed = ac_clock_hz;
    }
    ac_fw.flags = flags;
    ac_fw.armed += flags == 1u;
    return 0;
}

static int ac_notify(void)
{
    ac_fw.notified++;
    return ac_fw.notify_rc;
}

static void ac_reset(void)
{
    ac_fw.resets += ac_fw.flags == 1u;
}

static const struct tryboot_firmware ac_firmware = {
    .set_reboot_flags = ac_set_flags,
    .notify_reboot    = ac_notify,
    .reset            = ac_reset,
};

static void ac_put(const char *path, const char *text)
{
    static FIL fp;
    UINT n = 0;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, path, FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, text, (UINT)strlen(text), &n));
    TEST_ASSERT_EQUAL_UINT32(strlen(text), n);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

/* The settings of deploy/pi5/tryboot.txt that matter here. */
#define AC_GOOD_TXT   "# SLM-OS tryboot config\n"                           \
                      "# `[tryboot]` is NOT a filter section\n"             \
                      "\n"                                                  \
                      "kernel_address=0x80000\n"                            \
                      "kernel=tryboot.img\n"                                \
                      "armstub=armstub8-2712.bin\n"

/* deploy/pi5/tryboot.txt itself, with a NUL after it. */
__asm__(".pushsection .rodata\n"
        "ac_deployed_txt:\n"
        "    .incbin \"" DEPLOY_TRYBOOT_TXT "\"\n"
        "    .byte 0\n"
        ".popsection\n");
extern const char ac_deployed_txt[];

static void ac_txt_deployed(void)
{
    ac_put(TRYBOOT_TXT_PATH, ac_deployed_txt);
}

static void ac_txt_crlf(void)
{
    ac_put(TRYBOOT_TXT_PATH, "[all]\r\nkernel=kernel_2712.img\r\n"
                             "kernel=tryboot.img \r\narmstub=armstub8-2712.bin\r\n");
}

static void ac_txt_no_final_newline(void)
{
    ac_put(TRYBOOT_TXT_PATH, "#kernel=kernel_2712.img\n  kernel=tryboot.img");
}

static void ac_txt_missing(void)
{
    TEST_ASSERT_EQUAL_INT(FR_OK, f_unlink(TRYBOOT_TXT_PATH));
}

static void ac_txt_empty(void)
{
    ac_put(TRYBOOT_TXT_PATH, "");
}

static void ac_txt_kernel_in_comment(void)
{
    ac_put(TRYBOOT_TXT_PATH, "kernel_address=0x80000\n#kernel=tryboot.img\n");
}

static void ac_txt_last_kernel_wins(void)
{
    ac_put(TRYBOOT_TXT_PATH, "kernel=tryboot.img\r\nkernel=kernel_2712.img\r\n");
}

static void ac_txt_longer_name(void)
{
    ac_put(TRYBOOT_TXT_PATH, "kernel=tryboot.img.bak\n");
}

static void ac_txt_space_before_equals(void)
{
    ac_put(TRYBOOT_TXT_PATH, "kernel =tryboot.img\n");
}

static void ac_txt_other_board(void)
{
    ac_put(TRYBOOT_TXT_PATH, "[pi4]\nkernel=tryboot.img\n");
}

static void ac_txt_section_in_comment(void)
{
    ac_put(TRYBOOT_TXT_PATH, "# [tryboot]\nkernel=tryboot.img\n");
}

static void ac_txt_include(void)
{
    ac_put(TRYBOOT_TXT_PATH, "kernel=tryboot.img\ninclude extra.txt\n");
}

static void ac_txt_os_prefix(void)
{
    ac_put(TRYBOOT_TXT_PATH, "os_prefix=new/\nkernel=tryboot.img\n");
}

static void ac_txt_too_large(void)
{
    static char big[PAGE_SIZE + 2];
    memset(big, '#', sizeof(big) - 1u);
    memcpy(big, "kernel=tryboot.img\n", 19);
    ac_put(TRYBOOT_TXT_PATH, big);
}

static void ac_txt_binary(void)
{
    static FIL fp;
    UINT n = 0;
    static const char text[] = "kernel=tryboot.img\0\nkernel=other.img\n";
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, TRYBOOT_TXT_PATH, FA_WRITE | FA_CREATE_ALWAYS));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_write(&fp, text, sizeof(text) - 1u, &n));
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

/* Every read of the file's first sector fails. */
static void ac_bad_sector(const char *path)
{
    static FIL fp;
    TEST_ASSERT_EQUAL_INT(FR_OK, f_open(&fp, path, FA_READ));
    const FATFS *fs = fp.obj.fs;
    g_pc.bad_block = (uint32_t)(fs->database +
                                (LBA_t)(fp.obj.sclust - 2u) * fs->csize);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_close(&fp));
}

static void ac_txt_read_error(void)
{
    ac_bad_sector(TRYBOOT_TXT_PATH);
}

static void ac_image_read_error(void)
{
    ac_bad_sector(TRYBOOT_IMG_PATH);
}

static void ac_armstub_missing(void)
{
    TEST_ASSERT_EQUAL_INT(FR_OK, f_unlink(ARMSTUB_PATH));
}

static void ac_armstub_empty(void)
{
    ac_put(ARMSTUB_PATH, "");
}

static void ac_armstub_space(void)
{
    ac_put(TRYBOOT_TXT_PATH, "kernel=tryboot.img\narmstub = armstub8-2712.bin\n");
}

static void ac_autoboot(void)
{
    ac_put(AUTOBOOT_TXT_PATH, "[all]\ntryboot_a_b=1\nboot_partition=2\n"
                              "[tryboot]\nboot_partition=1\n");
}

static void ac_image_missing(void)
{
    TEST_ASSERT_EQUAL_INT(FR_OK, f_unlink(TRYBOOT_IMG_PATH));
}

static void ac_image_half_staged(void)
{
    damage_truncated_image(NULL);
}

static void ac_sidecar_missing(void)
{
    damage_no_sidecar(NULL);
}

struct ac_case {
    const char *name;
    void      (*edit)(void);
    const char *says;       /* part of the refusal */
};

static const struct ac_case ac_refused[] = {
    { "no tryboot.txt",          ac_txt_missing,             "no tryboot.txt" },
    { "empty tryboot.txt",       ac_txt_empty,               "no `kernel=tryboot.img`" },
    { "kernel= in a comment",    ac_txt_kernel_in_comment,   "no `kernel=tryboot.img`" },
    { "last kernel= is another", ac_txt_last_kernel_wins,    "another kernel" },
    { "longer kernel name",      ac_txt_longer_name,         "another kernel" },
    { "space before =",          ac_txt_space_before_equals, "another kernel" },
    { "kernel= for another board", ac_txt_other_board,       "[section]" },
    { "section in a comment",    ac_txt_section_in_comment,  "[section]" },
    { "include",                 ac_txt_include,             "`include`" },
    { "os_prefix",               ac_txt_os_prefix,           "`os_prefix`" },
    { "too large",               ac_txt_too_large,           "too large" },
    { "NUL in tryboot.txt",      ac_txt_binary,              "not a text file" },
    { "tryboot.txt unreadable",  ac_txt_read_error,          "cannot read tryboot.txt" },
    { "no armstub",              ac_armstub_missing,         "armstub8-2712.bin" },
    { "empty armstub",           ac_armstub_empty,           "armstub8-2712.bin" },
    { "space after armstub",     ac_armstub_space,           "`armstub=<file>`" },
    { "autoboot.txt",            ac_autoboot,                "autoboot.txt" },
    { "no tryboot.img",          ac_image_missing,           "no tryboot.img" },
    { "half-staged tryboot.img", ac_image_half_staged,       "tryboot.img" },
    { "tryboot.img unreadable",  ac_image_read_error,        "cannot read tryboot.img" },
    { "no tryboot.sha",          ac_sidecar_missing,         "tryboot.sha" },
};

/* The stand-in's reset returns, which activate must report. */
#define AC_NO_RESET   "the reset failed"

static const struct ac_case ac_accepted[] = {
    { "deploy/pi5/tryboot.txt",  ac_txt_deployed,         AC_NO_RESET },
    { "CRLF, [all], two kernel= lines", ac_txt_crlf,      AC_NO_RESET },
    { "no armstub, no final newline", ac_txt_no_final_newline, AC_NO_RESET },
};

/* The populated card plus what a tryboot needs, then the case's edit. */
static void ac_card(const struct ac_case *c)
{
    static FATFS fs;
    g_pc.bad_block = PC_NO_FAIL;
    pc_card_populate(3);
    fatfs_disk_attach(&g_pc.dev);
    TEST_ASSERT_EQUAL_INT(FR_OK, f_mount(&fs, VOL, 1));
    ac_put(TRYBOOT_TXT_PATH, AC_GOOD_TXT);
    ac_put(ARMSTUB_PATH, "stub");
    if (c->edit) {
        c->edit();
    }
    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    memset(&ac_fw, 0, sizeof(ac_fw));
}

static bool ac_files_work(void)
{
    return shell_execute("write /mnt/files/activate.txt ok") == 0 &&
           shell_execute("rm /mnt/files/activate.txt") == 0;
}

/* Run `cmd` on the case's card. True if activate armed and reset exactly as
 * `accept` says, left the flag clear, printed the case's text, wrote nothing to the card and left
 * /mnt/files usable. */
static bool ac_behaves(const struct ac_case *c, const char *cmd, bool accept)
{
    ac_card(c);
    if (Unity.current_test_failed) {
        return false;
    }
    const uint32_t writes = g_pc.writes;
    const int rc = pc_run_captured(cmd);
    const unsigned want = accept ? 1u : 0u;
    const bool ok = rc != 0 && ac_fw.armed == want && ac_fw.flags == 0u &&
                    ac_fw.notified == want && ac_fw.resets == want &&
                    strstr(pc_out, c->says) && g_pc.writes == writes &&
                    ac_files_work();
    if (!ok) {
        uart_printf("  %s, %s: rc=%d, armed %u, resets %u, printed: %s\n",
                    cmd, c->name, rc, ac_fw.armed, ac_fw.resets, pc_out);
    }
    return ok;
}

static unsigned ac_run_cases(const struct ac_case *cases, size_t count,
                             bool accept)
{
    unsigned bad = 0;
    pc_card_create();
    kernel_tryboot_firmware_for_test = &ac_firmware;
    for (size_t i = 0; g_pc.ready && i < count; i++) {
        bad += !ac_behaves(&cases[i], "kernel activate", accept);
        bad += !ac_behaves(&cases[i], "kernel activate force", accept);
    }
    kernel_tryboot_firmware_for_test = NULL;
    pc_card_destroy();
    return bad;
}

static void test_activate_refuses_without_a_bootable_set(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, ac_run_cases(ac_refused,
        sizeof(ac_refused) / sizeof(ac_refused[0]), false));
}

static void test_activate_arms_with_a_bootable_set(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, ac_run_cases(ac_accepted,
        sizeof(ac_accepted) / sizeof(ac_accepted[0]), true));
}

static void ac_failure_checks(void)
{
    /* The save fails: refused and not armed. `force` skips the save. */
    ac_card(&ac_accepted[0]);
    g_pc.sync_fails = true;
    TEST_ASSERT_TRUE(pc_run_captured("kernel activate") != 0);
    TEST_ASSERT_NOT_NULL(strstr(pc_out, "SYNC FAILED"));
    TEST_ASSERT_EQUAL_UINT32(0, ac_fw.armed + ac_fw.resets);
    (void)shell_execute("kernel activate force");
    TEST_ASSERT_EQUAL_UINT32(1, ac_fw.resets);
    g_pc.sync_fails = false;
    TEST_ASSERT_TRUE(ac_files_work());

    /* The firmware takes the flag but not the notification. */
    ac_card(&ac_accepted[0]);
    ac_fw.notify_rc = -1;
    TEST_ASSERT_TRUE(pc_run_captured("kernel activate") != 0);
    TEST_ASSERT_EQUAL_UINT32(1, ac_fw.armed);
    TEST_ASSERT_EQUAL_UINT32(0, ac_fw.flags);
    TEST_ASSERT_EQUAL_UINT32(0, ac_fw.resets);
    TEST_ASSERT_TRUE(ac_files_work());
    g_pc.bad = 0;
}

static int ac_clock_get(uint32_t *hz)
{
    *hz = ac_clock_hz;
    return 0;
}

static int ac_clock_max(uint32_t *hz)
{
    *hz = CPU_BOOST_TARGET_HZ;
    return 0;
}

static int ac_clock_set(uint32_t hz)
{
    ac_clock_hz = hz;
    return 0;
}

static bool ac_clock_gets_to(uint32_t hz)
{
    for (int i = 0; i < 300 && ac_clock_hz != hz; i++) {
        task_sleep_ms(10);
    }
    return ac_clock_hz == hz;
}

/* With the CPU clock raised for an SLM prompt, `kernel activate` puts it back
 * before it asks the firmware for anything. When the reset then fails, the
 * prompt, which still runs, gets its clock again (#1544). */
static void ac_clock_checks(void)
{
    static const struct cpu_boost_ops ops = {
        .get_rate = ac_clock_get, .get_max = ac_clock_max, .set_rate = ac_clock_set,
    };
    static const char *const cmds[] = { "kernel activate", "kernel activate force" };
    ac_clock_hz = 1512000000u;
    TEST_ASSERT_TRUE(cpu_boost_reset_for_test());
    TEST_ASSERT_EQUAL_INT(0, cpu_boost_start(&ops));
    const uint32_t token = cpu_boost_begin();
    for (uint32_t i = 0; i < 2u; i++) {
        ac_card(&ac_accepted[0]);
        ac_clock_when_armed = 0;
        TEST_ASSERT_TRUE(ac_clock_gets_to(CPU_BOOST_TARGET_HZ));
        TEST_ASSERT_TRUE(pc_run_captured(cmds[i]) != 0);
        TEST_ASSERT_EQUAL_UINT32(1, ac_fw.resets);
        TEST_ASSERT_EQUAL_UINT32(1512000000u, ac_clock_when_armed);
    }
    TEST_ASSERT_TRUE(ac_clock_gets_to(CPU_BOOST_TARGET_HZ));
    cpu_boost_end(token);
    TEST_ASSERT_TRUE(ac_clock_gets_to(1512000000u));
    g_pc.bad = 0;
}

static void test_activate_puts_the_cpu_clock_back(void)
{
    pc_card_create();
    g_pc.bad = 1;
    kernel_tryboot_firmware_for_test = &ac_firmware;
    if (g_pc.ready) {
        ac_clock_checks();
    }
    kernel_tryboot_firmware_for_test = NULL;
    (void)cpu_boost_reset_for_test();
    pc_card_destroy();
    TEST_ASSERT_EQUAL_UINT32(0, g_pc.bad);
}

static void test_activate_failure_leaves_nothing_armed(void)
{
    pc_card_create();
    g_pc.bad = 1;
    kernel_tryboot_firmware_for_test = &ac_firmware;
    if (g_pc.ready) {
        ac_failure_checks();
    }
    kernel_tryboot_firmware_for_test = NULL;
    pc_card_destroy();
    TEST_ASSERT_EQUAL_UINT32(0, g_pc.bad);
}

#endif /* ENABLE_BOOT_TESTS */

/* A TEST_FILTER run starts before the shell task has registered the
 * external commands; in a full run `kernel` is already there. */
static void ensure_kernel_command(void)
{
    extern shell_cmd_t external_commands[];
    extern int num_external_commands;
    for (int i = 0; i < num_external_commands; i++) {
        if (strcmp(external_commands[i].name, "kernel") == 0) {
            return;
        }
    }
    kernel_cmd_register_shell();
}

int test_suite_kernel_cmd(void)
{
    UnityBegin("kernel admin command surface tests");

    /* One-time payload + expected-hash setup. */
    build_source_payload();
    ensure_kernel_command();

    RUN_TEST(test_status_runs_without_card_or_stage);
    RUN_TEST(test_stage_writes_image_and_sha_sidecar);
    RUN_TEST(test_stage_rejects_missing_source);
    RUN_TEST(test_promote_renames_tryboot_to_kernel);
    RUN_TEST(test_promote_without_stage_fails);
    RUN_TEST(test_rollback_clears_staged_state);
    RUN_TEST(test_rollback_when_empty_is_idempotent);
    RUN_TEST(test_full_lifecycle_stage_promote_stage_rollback);
    RUN_TEST(test_unknown_subcommand_rejected);
    RUN_TEST(test_no_subcommand_rejected);
    RUN_TEST(test_promote_power_cut_keeps_a_whole_kernel);
    RUN_TEST(test_rollback_after_promote_power_cut_keeps_kernel);
    RUN_TEST(test_promote_after_promote_power_cut_keeps_kernel);
    RUN_TEST(test_promote_write_error_keeps_a_whole_kernel);
    RUN_TEST(test_promote_reordered_writes_keep_a_whole_kernel);
    RUN_TEST(test_rollback_after_reordered_promote_keeps_kernel);
    RUN_TEST(test_promote_after_reordered_promote_keeps_kernel);
    RUN_TEST(test_stage_after_promote_power_cut_keeps_kernel);
    RUN_TEST(test_promote_frees_the_old_kernel);
    RUN_TEST(test_promote_refuses_missing_sidecar);
    RUN_TEST(test_promote_refuses_malformed_sidecar);
    RUN_TEST(test_promote_refuses_image_not_matching_sidecar);
    RUN_TEST(test_promote_refuses_truncated_image);
    RUN_TEST(test_promote_refuses_empty_image);
    RUN_TEST(test_promote_refuses_bad_second_fat);
    RUN_TEST(test_promote_after_stage_power_cut_keeps_a_whole_kernel);
    RUN_TEST(test_rollback_after_cut_and_host_edit_frees_no_other_file);
    RUN_TEST(test_promote_after_cut_and_host_edit_frees_no_other_file);
    RUN_TEST(test_stage_after_cut_and_host_edit_frees_no_other_file);
    RUN_TEST(test_status_warns_after_promote_power_cut);
    RUN_TEST(test_stage_and_promote_refuse_fat16);
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_activate_refuses_without_a_bootable_set);
    RUN_TEST(test_activate_arms_with_a_bootable_set);
    RUN_TEST(test_activate_failure_leaves_nothing_armed);
    RUN_TEST(test_activate_puts_the_cpu_clock_back);
#endif

    return UnityEnd();
}
