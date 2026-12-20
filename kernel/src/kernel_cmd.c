/*
 * kernel_cmd.c — `kernel` admin shell command surface.
 *
 * Stage 4 of the dynamic-kernel-replace plan (#370). See
 * `kernel/include/kernel_cmd.h` for the public API and the
 * subcommand contract; `docs/archive/plans/dynamic-kernel-replace-plan.md` for
 * the overall design.
 *
 * Backend wiring goes through `boot_media_acquire/release`
 * (kernel/src/boot_media.c) so the SDHCI controller is created
 * once and pinned via the keep-alive ref for the kernel's
 * lifetime. boot_media's platform dispatch picks the right
 * sdhci_create_* function per platform; on platforms without an
 * SDHCI backend acquire returns NULL and every subcommand reports
 * "no boot partition" cleanly. The pin matters on Pi 5 — without
 * it, repeated kernel_cmd subcommands wedge the firmware mailbox.
 * See `docs/archive/test-runs/pi5-sdhci-real-card-verification.md` for the
 * empirical trace and #371 sub-task 5 for the discovery.
 */

#include "platform.h"

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "kernel_cmd.h"
#include "shell.h"
#include "shell_internal.h"  /* shell_sync_before */
#include "files_mount.h"
#include "blkdev.h"
#include "vfs.h"
#include "pmm.h"
#include "config.h"
#include "debug.h"
#include "sha256.h"
#include "fat32.h"
#include "fat_entry.h"
#include "boot_media.h"
#include "../lib/fatfs/ff.h"
#include "smp.h"            /* psci_system_reset */
#include "cpu_boost.h"
#include "build_info.h"     /* SLMOS_VERSION etc. */

#if defined(PLATFORM_RASPI5)
#include "bcm_mailbox.h"   /* tryboot mailbox tags (Stage 1) */
#endif

/* ---- Constants. ---- */

#define VOL                       "0:"
#define KERNEL_IMG_PATH           VOL "/kernel_2712.img"
#define TRYBOOT_IMG_PATH          VOL "/tryboot.img"
#define TRYBOOT_SHA_PATH          VOL "/tryboot.sha"
#define TRYBOOT_TXT_PATH          VOL "/tryboot.txt"
#define AUTOBOOT_TXT_PATH         VOL "/autoboot.txt"

/* Holds the old kernel's clusters while promote switches kernels. Exists
 * only inside promote, or on a card whose power was cut during one. */
#define OLD_KERNEL_PATH           VOL "/kernel_2712.old"

/* Cap a staged kernel image at 16 MB. The Pi 5 production kernel
 * is around 1–4 MB; 16 MB is a generous header against ELF growth
 * without committing arbitrarily large PMM allocations. */
#define KERNEL_STAGE_MAX_BYTES    (16u * 1024u * 1024u)

/* Streaming buffer for VFS → FatFs copy. One PMM page; small
 * enough that a stage of a 4 MB image needs ~1024 chunks but each
 * chunk's I/O is bounded. */
#define STAGE_CHUNK_BYTES         PAGE_SIZE

#if defined(CONFIG_PROMOTE_STRETCH_MS)
#define STRETCH_STR2(x)           #x
#define STRETCH_STR(x)            STRETCH_STR2(x)
#if defined(CONFIG_PROMOTE_HAMMER_SWITCH)
#define STRETCH_HAMMER            "ON"
#else
#define STRETCH_HAMMER            "OFF"
#endif
/* Printed at boot and by `kernel status`, so that no capture from this
 * build passes for one from a normal kernel. */
#define STRETCH_NOTE              "[promote-cut] VALIDATION BUILD: " \
                                  "PROMOTE_STRETCH_MS=" \
                                  STRETCH_STR(CONFIG_PROMOTE_STRETCH_MS) \
                                  " PROMOTE_HAMMER_SWITCH=" STRETCH_HAMMER "\n"
#endif

/* ---- Boot-partition lifecycle helpers. ---- */

/* Single static FATFS for the volume; FatFs is non-reentrant
 * (FF_FS_REENTRANT=0) and the shell dispatcher serializes
 * mutating commands, so one struct is sufficient. */
static FATFS g_kernel_fs;
static struct blkdev *g_kernel_dev;

/*
 * Probe the SDHCI controller, attach to FatFs, and mount partition
 * 1. Returns 0 on success, negative on any failure (controller
 * absent, no card, no FAT32 partition). Caller MUST pair every
 * successful return with `boot_volume_unmount()` before returning
 * to the shell — even error paths after mount need to detach so
 * subsequent subcommands aren't fighting a stuck volume. Goes
 * through boot_media_acquire/release so the controller is
 * created once and pinned via the keep-alive ref. See the
 * file-level docblock for why this matters on Pi 5.
 */
static int boot_volume_mount(void)
{
    if (g_kernel_dev) {
        ERROR("kernel: boot volume already mounted (lifecycle bug)");
        return -1;
    }
    g_kernel_dev = boot_media_acquire();
    if (!g_kernel_dev) {
        return -1;
    }
    fatfs_disk_attach(g_kernel_dev);
    FRESULT res = f_mount(&g_kernel_fs, VOL, /*opt=*/1);
    if (res != FR_OK) {
        ERROR("kernel: f_mount(\"%s\") = %d (no FAT32 on partition 1?)",
              VOL, res);
        fatfs_disk_detach();
        boot_media_release(g_kernel_dev);
        g_kernel_dev = NULL;
        return -1;
    }
    return 0;
}

static void boot_volume_unmount(void)
{
    if (!g_kernel_dev) {
        return;
    }
    f_mount(NULL, VOL, 0);
    fatfs_disk_detach();
    boot_media_release(g_kernel_dev);
    g_kernel_dev = NULL;
}

/* ---- File-existence helpers. ---- */

static bool fat_file_exists(const char *path)
{
    FILINFO fno;
    return f_stat(path, &fno) == FR_OK;
}

/* Hex-encode is provided by `kernel/lib/sha256.c::sha256_bytes_to_hex`
 * (added on main alongside the vendored SHA-256 lib). The .sha
 * sidecar uses it directly. */

/* fat_entry_get() that reports a missing file as an empty one. */
static FRESULT entry_or_none(const char *path, bool *exists, DWORD *cluster,
                             DWORD *size)
{
    *cluster = 0;
    *size = 0;
    FRESULT res = fat_entry_get(path, cluster, size);
    *exists = res == FR_OK;
    return res == FR_NO_FILE ? FR_OK : res;
}

/*
 * Remove `path`, and free its clusters only if they are provably its own.
 * f_unlink frees whatever a name points at. After a cut promote that can
 * be the active kernel, and once another system has edited the card it can
 * be any file. In those cases the entry is emptied first. Clusters that
 * nothing else owns are then lost until a host repairs the card, which is
 * the harmless mistake. A missing file is not an error.
 */
static FRESULT remove_name(const char *path)
{
    bool exists, kernel_exists, exclusive;
    DWORD cluster, size, kernel_cluster, kernel_size;
    FRESULT res = entry_or_none(path, &exists, &cluster, &size);
    if (res != FR_OK || !exists) {
        return res;
    }
    if (cluster != 0) {
        res = entry_or_none(KERNEL_IMG_PATH, &kernel_exists, &kernel_cluster,
                            &kernel_size);
        if (res != FR_OK) {
            return res;
        }
        exclusive = false;
        if (cluster != kernel_cluster) {
            res = fat_chain_exclusive(&g_kernel_fs, cluster, size, &exclusive);
            if (res != FR_OK) {
                return res;
            }
            if (!exclusive) {
                shell_printf("kernel: removed the name %s but did not free its "
                             "clusters: they may belong to another file. Space "
                             "may be lost until the card is checked on a host.\n",
                             path);
            }
        }
        if (!exclusive) {
            res = fat_entry_repoint(&g_kernel_fs, VOL, path, 0, 0);
            if (res != FR_OK) {
                return res;
            }
        }
    }
    return f_unlink(path);
}

/* What a promote that lost power left on the card. */
struct cut_promote {
    bool old_name;      /* kernel_2712.old exists */
    bool shared;        /* tryboot.img names the active kernel's clusters */
    bool switched;      /* it had switched kernels; only cleaning up was left */
};

static FRESULT find_cut_promote(struct cut_promote *cut)
{
    bool has_kernel, has_tryboot;
    DWORD kernel, tryboot, old, size;

    FRESULT res = entry_or_none(KERNEL_IMG_PATH, &has_kernel, &kernel, &size);
    if (res == FR_OK) {
        res = entry_or_none(TRYBOOT_IMG_PATH, &has_tryboot, &tryboot, &size);
    }
    if (res == FR_OK) {
        res = entry_or_none(OLD_KERNEL_PATH, &cut->old_name, &old, &size);
    }
    if (res != FR_OK) {
        return res;
    }
    cut->shared = tryboot != 0 && tryboot == kernel;
    /* Promote gives kernel_2712.old the old clusters before the switch and
     * empties tryboot.img after it. */
    cut->switched = cut->shared ||
                    (has_kernel && tryboot == 0 && old != 0 && old != kernel);
    return FR_OK;
}

/*
 * Clear what a promote leaves behind when the power is cut during it
 * (#1552). `*switched` is set when that promote had already switched
 * kernels; its staged names are then gone. The volume must be mounted.
 */
static FRESULT finish_cut_promote(bool *switched)
{
    struct cut_promote cut;
    *switched = false;
    FRESULT res = find_cut_promote(&cut);
    if (res != FR_OK) {
        return res;
    }
    if (!fat_file_exists(KERNEL_IMG_PATH)) {
        return FR_OK;       /* leave kernel_2712.old: it may be the only copy */
    }
    if (cut.switched) {
        res = remove_name(TRYBOOT_IMG_PATH);
        if (res == FR_OK) {
            res = f_unlink(TRYBOOT_SHA_PATH);
        }
        if (res != FR_OK && res != FR_NO_FILE) {
            return res;
        }
        *switched = true;
    }
    return remove_name(OLD_KERNEL_PATH);
}

/* ---- subcommand: status ---- */

static int cmd_kernel_status(int argc, char *argv[])
{
    (void)argc; (void)argv;

    /* Always report the running kernel's identity, even if the
     * boot volume can't be mounted — tells the operator which
     * build is on the wire regardless of card state. */
    shell_printf("running kernel: SLM-OS " SLMOS_VERSION
                 " (build " SLMOS_BUILD_STAMP ", sha " SLMOS_BUILD_SHA ")\n");
#if defined(CONFIG_PROMOTE_STRETCH_MS)
    shell_puts(STRETCH_NOTE);
#endif

    if (boot_volume_mount() < 0) {
        shell_puts("boot volume:    unavailable (no SDHCI controller, "
                   "no card, or no FAT32 on partition 1)\n");
        /* Reporting "boot volume unavailable" is the *purpose* of
         * status on platforms without an SD-backed boot path
         * (Jetson, the QEMU x86 ISA-debug-exit harness, etc.);
         * returning -1 would have the shell print
         * "Command returned error: -1" right after a successful
         * informational print, confusing the operator into thinking
         * the status query itself failed. The status was reported
         * — that's success. */
        return 0;
    }

    struct cut_promote cut;
    FRESULT cut_res = find_cut_promote(&cut);
    if (cut_res != FR_OK) {
        shell_printf("WARNING: cannot check the card for a promote that lost "
                     "power (rc=%d)\n", cut_res);
    } else if (cut.old_name || cut.shared) {
        shell_puts("WARNING: a promote lost power on this card. Run "
                   "`kernel rollback` before the card is edited or checked on "
                   "another system; until then that can destroy a kernel.\n");
    }

    bool has_tryboot = fat_file_exists(TRYBOOT_IMG_PATH);
    bool has_sha     = fat_file_exists(TRYBOOT_SHA_PATH);
    bool has_kernel  = fat_file_exists(KERNEL_IMG_PATH);

    if (has_tryboot && has_sha) {
        FILINFO fno;
        f_stat(TRYBOOT_IMG_PATH, &fno);
        shell_printf("staged image:   tryboot.img (%lu bytes), "
                     "tryboot.sha present\n",
                     (unsigned long)fno.fsize);
    } else if (has_tryboot) {
        shell_puts("staged image:   tryboot.img present BUT tryboot.sha "
                   "missing — re-stage to repair\n");
    } else if (has_sha) {
        shell_puts("staged image:   tryboot.sha present BUT tryboot.img "
                   "missing — orphan sidecar (rollback to clean up)\n");
    } else {
        shell_puts("staged image:   none\n");
    }

    if (has_kernel) {
        FILINFO fno;
        f_stat(KERNEL_IMG_PATH, &fno);
        shell_printf("active kernel:  kernel_2712.img (%lu bytes)\n",
                     (unsigned long)fno.fsize);
    } else {
        shell_puts("active kernel:  kernel_2712.img missing — card may "
                   "be unformatted\n");
    }

    boot_volume_unmount();
    return 0;
}

/* ---- subcommand: stage ---- */

/*
 * Read a chunk of the source file from the VFS into `buf`,
 * resuming at `offset`. Returns the bytes read, 0 on EOF, -1 on
 * error.
 */
static int stage_read_chunk(const char *src, size_t offset,
                            uint8_t *buf, size_t want)
{
    int got = vfs_read_path(src, (char *)buf, want, offset);
    return got;
}

static int cmd_kernel_stage(int argc, char *argv[])
{
    if (argc != 1) {
        shell_puts("usage: kernel stage <vfs-path>\n");
        return -1;
    }
    const char *src = argv[0];

    /* Stat source for size validation + buffer sizing. */
    struct vfs_entry_info info;
    if (vfs_stat_path(src, &info) < 0) {
        shell_printf("stage: source not found: %s\n", src);
        return -1;
    }
    if (info.type != 0) {  /* 0 = file */
        shell_printf("stage: %s is not a file\n", src);
        return -1;
    }
    if (info.size == 0) {
        shell_puts("stage: source file is empty\n");
        return -1;
    }
    if (info.size > KERNEL_STAGE_MAX_BYTES) {
        shell_printf("stage: source %u bytes exceeds %u-byte cap\n",
                     info.size, KERNEL_STAGE_MAX_BYTES);
        return -1;
    }

    uint32_t total = info.size;

    /* Allocate the streaming buffer once. */
    void *chunk = pmm_alloc_pages(1);
    if (!chunk) {
        shell_puts("stage: PMM exhausted allocating stream buffer\n");
        return -1;
    }

    if (boot_volume_mount() < 0) {
        shell_puts("stage: boot volume unavailable\n");
        pmm_free_pages(chunk, 1);
        return -1;
    }

    bool promoted;
    FRESULT res = finish_cut_promote(&promoted);
    if (res != FR_OK) {
        shell_printf("stage: cannot clean up after a cut promote (rc=%d)\n", res);
        boot_volume_unmount();
        pmm_free_pages(chunk, 1);
        return -1;
    }

    /* promote refuses any other FAT type, and the owner check that lets a
     * stale staged image be freed needs FAT32. */
    if (g_kernel_fs.fs_type != FS_FAT32) {
        shell_puts("stage: refused, the boot partition is not FAT32\n");
        boot_volume_unmount();
        pmm_free_pages(chunk, 1);
        return -1;
    }

    /* Remove a stale image rather than truncate it: truncating frees its
     * clusters without asking whose they are. */
    FIL fp;
    res = remove_name(TRYBOOT_IMG_PATH);
    if (res == FR_OK) {
        res = f_open(&fp, TRYBOOT_IMG_PATH, FA_WRITE | FA_CREATE_NEW);
    }
    if (res != FR_OK) {
        shell_printf("stage: f_open(%s) = %d\n", TRYBOOT_IMG_PATH, res);
        boot_volume_unmount();
        pmm_free_pages(chunk, 1);
        return -1;
    }

    /* Stream copy + incremental SHA-256. */
    struct sha256_ctx hash;
    sha256_init(&hash);

    int rc = 0;
    uint32_t copied = 0;
    while (copied < total) {
        uint32_t want = total - copied;
        if (want > STAGE_CHUNK_BYTES) want = STAGE_CHUNK_BYTES;

        int got = stage_read_chunk(src, copied, chunk, want);
        if (got < 0) {
            shell_printf("stage: VFS read failed at offset %u\n", copied);
            rc = -1; break;
        }
        if (got == 0) {
            shell_printf("stage: short read at offset %u (expected %u more)\n",
                         copied, want);
            rc = -1; break;
        }

        sha256_update(&hash, chunk, (size_t)got);

        UINT written = 0;
        res = f_write(&fp, chunk, (UINT)got, &written);
        if (res != FR_OK || written != (UINT)got) {
            shell_printf("stage: f_write at offset %u failed (rc=%d, %u/%d)\n",
                         copied, res, written, got);
            rc = -1; break;
        }

        copied += (uint32_t)got;
    }

    res = f_close(&fp);
    if (rc == 0 && res != FR_OK) {
        shell_printf("stage: f_close(%s) = %d\n", TRYBOOT_IMG_PATH, res);
        rc = -1;
    }

    if (rc == 0) {
        /* Write the sidecar as 64 hex chars + newline + NUL. */
        uint8_t digest[SHA256_DIGEST_LEN];
        sha256_final(&hash, digest);

        /* sha256_bytes_to_hex writes SHA256_HEX_LEN chars + NUL.
         * The sidecar wants a trailing newline too, hence the +2. */
        char hex[SHA256_HEX_LEN + 2];
        sha256_bytes_to_hex(digest, hex);
        hex[SHA256_HEX_LEN] = '\n';
        hex[SHA256_HEX_LEN + 1] = '\0';

        FIL sidecar;
        res = f_open(&sidecar, TRYBOOT_SHA_PATH,
                     FA_WRITE | FA_CREATE_ALWAYS);
        if (res == FR_OK) {
            UINT written = 0;
            f_write(&sidecar, hex, SHA256_HEX_LEN + 1, &written);
            f_close(&sidecar);
            if (written != SHA256_HEX_LEN + 1) {
                shell_puts("stage: short write of tryboot.sha sidecar\n");
                rc = -1;
            }
        } else {
            shell_printf("stage: f_open(%s) = %d\n", TRYBOOT_SHA_PATH, res);
            rc = -1;
        }

        if (rc == 0) {
            shell_printf("staged %u bytes from %s; sha = ",
                         total, src);
            shell_puts(hex);  /* trailing newline included */
        }
    }

    /* On failure leave any partial tryboot.img on the card; the next
     * `kernel rollback` cleans it up. Better than silently deleting
     * — the operator can inspect what's there. */

    boot_volume_unmount();
    pmm_free_pages(chunk, 1);
    return rc;
}

/* ---- subcommand: activate ---- */

#if defined(ENABLE_BOOT_TESTS)
const struct tryboot_firmware *volatile kernel_tryboot_firmware_for_test;
#endif

/* NULL on a platform without tryboot. */
static const struct tryboot_firmware *tryboot_firmware(void)
{
#if defined(ENABLE_BOOT_TESTS)
    if (kernel_tryboot_firmware_for_test) {
        return kernel_tryboot_firmware_for_test;
    }
#endif
#if defined(PLATFORM_RASPI5)
    static const struct tryboot_firmware pi5 = {
        .set_reboot_flags = bcm_mailbox_set_reboot_flags,
        .notify_reboot    = bcm_mailbox_notify_reboot,
        .reset            = psci_system_reset,
    };
    return &pi5;
#else
    return NULL;
#endif
}

static int verify_staged_image(const char *cmd, DWORD cluster, DWORD size);

static bool is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* What follows `key` on the line, or NULL when the line sets something else.
 * For `key=value` the result starts with the '='. */
static const char *after_key(const char *line, const char *key)
{
    size_t n = strlen(key);
    if (strncmp(line, key, n) != 0) {
        return NULL;
    }
    char c = line[n];
    bool longer_key = c == '_' || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    return longer_key ? NULL : line + n;
}

/*
 * Does this tryboot.txt make the firmware load tryboot.img? Returns NULL if
 * so, with the armstub file it names in `*armstub` (NULL if none), else the
 * reason why not. As in the firmware a later line overrides an earlier one.
 * What this function cannot judge (filters for other boards, included files)
 * is refused, and so is a comment that starts with a section name: the Pi 5
 * firmware has taken `# [tryboot]` for a section
 * (docs/archive/test-runs/pi5-tryboot-verification.md). `text` has room for a NUL at text[len] and is modified.
 */
static const char *check_tryboot_txt(char *text, size_t len,
                                     const char **armstub)
{
    const char *kernel = NULL;
    const char *value;
    *armstub = NULL;
    text[len] = '\0';
    if (strlen(text) != len) {
        return "is not a text file";
    }
    for (char *line = text, *next; line; line = next) {
        next = strchr(line, '\n');
        char *end = next ? next++ : line + strlen(line);
        while (end > line && is_blank(end[-1])) {
            end--;
        }
        *end = '\0';
        while (is_blank(*line)) {
            line++;
        }
        const char *section = line;
        while (*section == '#' || is_blank(*section)) {
            section++;
        }
        if (*section == '[' && strcmp(section, "[all]") != 0) {
            return "has a [section] other than [all] (one at the start of a "
                   "comment counts too)";
        }
        if (after_key(line, "include") || after_key(line, "os_prefix")) {
            return "uses `include` or `os_prefix`, which this command cannot "
                   "check";
        }
        value = after_key(line, "kernel");
        if (value) {
            kernel = value;
        }
        value = after_key(line, "armstub");
        if (value) {
            *armstub = value;
        }
    }
    if (!kernel) {
        return "has no `kernel=tryboot.img` line";
    }
    if (strcmp(kernel, "=tryboot.img") != 0) {
        return "names another kernel: the last `kernel` line must be "
               "`kernel=tryboot.img`";
    }
    if (*armstub && *(*armstub)++ != '=') {
        return "has an `armstub` line that is not `armstub=<file>`";
    }
    return NULL;
}

/* Is `name` a file with contents in the root of the boot partition? */
static bool boot_file_usable(const char *name)
{
    char path[64] = VOL "/";
    FILINFO fno;
    size_t n = strlen(path);
    if (strlen(name) >= sizeof(path) - n) {
        return false;
    }
    strcpy(path + n, name);
    return f_stat(path, &fno) == FR_OK && !(fno.fattrib & AM_DIR) &&
           fno.fsize > 0;
}

static int verify_tryboot_txt(void)
{
    static const char fix[] = "Put deploy/pi5/tryboot.txt on the card's boot "
                              "partition as tryboot.txt.";
    char *text = pmm_alloc_pages(1);
    if (!text) {
        shell_puts("activate: PMM exhausted allocating read buffer\n");
        return -1;
    }
    FIL fp;
    UINT got = 0;
    int rc = -1;
    FRESULT res = f_open(&fp, TRYBOOT_TXT_PATH, FA_READ);
    if (res == FR_OK) {
        res = f_read(&fp, text, PAGE_SIZE, &got);
        f_close(&fp);
    }
    if (res == FR_NO_FILE) {
        shell_printf("activate: refused, the card has no tryboot.txt. The "
                     "firmware would find nothing to boot and the board could "
                     "stay dead (#1572). %s\n", fix);
    } else if (res != FR_OK) {
        shell_printf("activate: refused, cannot read tryboot.txt (rc=%d)\n",
                     res);
    } else if (got == PAGE_SIZE) {
        shell_printf("activate: refused, tryboot.txt is too large to check "
                     "(limit %u bytes). %s\n", (unsigned)PAGE_SIZE - 1u, fix);
    } else {
        const char *armstub;
        const char *why = check_tryboot_txt(text, got, &armstub);
        if (why) {
            shell_printf("activate: refused, tryboot.txt %s. %s\n", why, fix);
        } else if (armstub && !boot_file_usable(armstub)) {
            shell_printf("activate: refused, tryboot.txt names the armstub "
                         "`%s`, which is missing, empty or unreadable. Add "
                         "that file, or remove the armstub line if config.txt "
                         "has none.\n", armstub);
        } else {
            rc = 0;
        }
    }
    pmm_free_pages(text, 1);
    return rc;
}

/*
 * Refuse unless the armed boot has everything it needs. The firmware does
 * not fall back to config.txt when it cannot use tryboot.txt, and a Pi 5
 * has stayed silent over cold power cycles after that (#462, #1572).
 */
static int verify_tryboot_set(void)
{
    DWORD cluster, size;
    FRESULT res = fat_entry_get(TRYBOOT_IMG_PATH, &cluster, &size);
    if (res == FR_NO_FILE) {
        shell_puts("activate: no tryboot.img staged — run `kernel stage` first\n");
        return -1;
    }
    if (res != FR_OK) {
        shell_printf("activate: cannot open tryboot.img (rc=%d)\n", res);
        return -1;
    }
    FILINFO fno;
    res = f_stat(AUTOBOOT_TXT_PATH, &fno);
    if (res == FR_OK) {
        shell_puts("activate: refused, the card has an autoboot.txt, which can "
                   "send the tryboot to another partition. Rename it to "
                   "autoboot.txt.disabled first.\n");
        return -1;
    }
    if (res != FR_NO_FILE) {
        shell_printf("activate: refused, cannot look for autoboot.txt "
                     "(rc=%d)\n", res);
        return -1;
    }
    if (verify_tryboot_txt() != 0) {
        return -1;
    }
    return verify_staged_image("activate", cluster, size);
}

static int cmd_kernel_activate(int argc, char *argv[])
{
    /* argv holds what follows the subcommand. */
    const bool force = argc == 1 && strcmp(argv[0], "force") == 0;
    if (argc > 0 && !force) {
        shell_puts("Usage: kernel activate [force]\n");
        return -1;
    }

    /* `force` does not skip these checks. They come before the save, which
     * freezes /mnt/files, and before the flag is armed: a refusal must leave
     * nothing frozen and nothing armed. */
    if (boot_volume_mount() < 0) {
        shell_puts("activate: boot volume unavailable\n");
        return -1;
    }
    int rc = verify_tryboot_set();
    boot_volume_unmount();
    if (rc != 0) {
        return -1;
    }

    if (!shell_sync_before("kernel activate", force)) {
        return -1;
    }

    const struct tryboot_firmware *fw = tryboot_firmware();
    if (!fw) {
        /* QEMU and the other boards: everything up to here can be tested. */
        shell_puts("activate: no tryboot mailbox on this platform; "
                   "would reset on Pi 5\n");
        files_thaw();
        return 0;
    }

    /* The CPU clock back first, as `reboot` does (#1544). */
    (void)cpu_boost_leave(!force, CPU_BOOST_LEAVE_MS);

    const char *step = "SET_REBOOT_FLAGS";
    rc = fw->set_reboot_flags(1);
    if (rc == 0) {
        step = "NOTIFY_REBOOT";
        rc = fw->notify_reboot();
    }
    if (rc == 0) {
        shell_puts("activate: tryboot armed; resetting...\n");
        fw->reset();
        /* Not reached on a Pi 5: psci_system_reset() does not return. */
        step = "the reset";
        rc = -1;
    }
    shell_printf("activate: %s failed (rc=%d)\n", step, rc);
    if (fw->set_reboot_flags(0) != 0) {
        shell_puts("activate: the tryboot flag could not be cleared. The "
                   "next reboot may boot tryboot.img once: leave the "
                   "tryboot files on the card until then.\n");
    }
    cpu_boost_stay();
    files_thaw();
    return rc;
}

/* ---- subcommand: promote ---- */

#if defined(CONFIG_PROMOTE_STRETCH_MS)
/* Validation build (#1552): names the step in each block write's marker. */
#define PROMOTE_STEP(name)  (g_promote_step = (name))
#else
#define PROMOTE_STEP(name)  ((void)0)
#endif

/* Read tryboot.sha: 64 hex digits, then a line end, a blank or nothing.
 * Returns false when the file is missing or is anything else. */
static bool read_sidecar(char hex[SHA256_HEX_LEN + 1])
{
    FIL fp;
    UINT got = 0;
    char text[SHA256_HEX_LEN + 1];

    if (f_open(&fp, TRYBOOT_SHA_PATH, FA_READ) != FR_OK) {
        return false;
    }
    FRESULT res = f_read(&fp, text, sizeof(text), &got);
    f_close(&fp);
    if (res != FR_OK || got < SHA256_HEX_LEN) {
        return false;
    }
    for (UINT i = 0; i < SHA256_HEX_LEN; i++) {
        char c = text[i];
        if (c >= 'A' && c <= 'F') {
            c = (char)(c - 'A' + 'a');
        }
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
        hex[i] = c;
    }
    hex[SHA256_HEX_LEN] = '\0';
    if (got == SHA256_HEX_LEN) {
        return true;
    }
    char end = text[SHA256_HEX_LEN];
    return end == '\n' || end == '\r' || end == ' ';
}

/* SHA-256 of tryboot.img as it reads back from the card. */
static int hash_staged_image(const char *cmd, char hex[SHA256_HEX_LEN + 1])
{
    void *chunk = pmm_alloc_pages(1);
    if (!chunk) {
        shell_printf("%s: PMM exhausted allocating read buffer\n", cmd);
        return -1;
    }
    FIL fp;
    FRESULT res = f_open(&fp, TRYBOOT_IMG_PATH, FA_READ);
    if (res == FR_OK) {
        struct sha256_ctx hash;
        uint8_t digest[SHA256_DIGEST_LEN];
        UINT got = 0;
        sha256_init(&hash);
        do {
            res = f_read(&fp, chunk, STAGE_CHUNK_BYTES, &got);
            if (res == FR_OK) {
                sha256_update(&hash, chunk, got);
            }
        } while (res == FR_OK && got == STAGE_CHUNK_BYTES);
        f_close(&fp);
        sha256_final(&hash, digest);
        sha256_bytes_to_hex(digest, hex);
    }
    pmm_free_pages(chunk, 1);
    if (res != FR_OK) {
        shell_printf("%s: cannot read tryboot.img (rc=%d)\n", cmd, res);
        return -1;
    }
    return 0;
}

/* Refuse anything but a complete image on sound clusters: an interrupted
 * `kernel stage` leaves a short or empty tryboot.img. */
static int verify_staged_image(const char *cmd, DWORD cluster, DWORD size)
{
    char want[SHA256_HEX_LEN + 1];
    char have[SHA256_HEX_LEN + 1];

    if (!read_sidecar(want)) {
        shell_printf("%s: refused, tryboot.sha is missing or unreadable. "
                     "The staged image cannot be checked; run `kernel stage` "
                     "again. The active kernel is unchanged.\n", cmd);
        return -1;
    }
    if (size == 0) {
        shell_printf("%s: refused, tryboot.img is empty; run `kernel stage` "
                     "again. The active kernel is unchanged.\n", cmd);
        return -1;
    }
    if (g_kernel_fs.fs_type != FS_FAT32) {
        shell_printf("%s: refused, the boot partition is not FAT32. The "
                     "active kernel is unchanged.\n", cmd);
        return -1;
    }
    FRESULT res = fat_chain_check(&g_kernel_fs, cluster, size);
    if (res != FR_OK) {
        shell_printf("%s: refused, the card's FAT is wrong for "
                     "tryboot.img (rc=%d); run `kernel stage` again. The "
                     "active kernel is unchanged.\n", cmd, res);
        return -1;
    }
    if (hash_staged_image(cmd, have) != 0) {
        return -1;
    }
    if (strcmp(want, have) != 0) {
        shell_printf("%s: refused, tryboot.img does not match "
                     "tryboot.sha; run `kernel stage` again. The active "
                     "kernel is unchanged.\n  expected %s\n  found    %s\n",
                     cmd, want, have);
        return -1;
    }
    /* Another name on these clusters would let a later delete of that file
     * destroy the new kernel. */
    bool exclusive;
    res = fat_chain_exclusive(&g_kernel_fs, cluster, size, &exclusive);
    if (res != FR_OK || !exclusive) {
        shell_printf("%s: refused, tryboot.img may share its clusters "
                     "with another file (rc=%d); run `kernel stage` again. "
                     "The active kernel is unchanged.\n", cmd, res);
        return -1;
    }
    return 0;
}

/*
 * Make kernel_2712.img name the staged image's clusters. The switch is the
 * one block write inside the second fat_entry_repoint(): the card holds
 * the whole old kernel under that name until then and the whole new one
 * after. The old clusters get a second name first, so that they can be
 * freed afterwards and not before.
 */
static FRESULT switch_kernel(DWORD new_cluster, DWORD new_size)
{
    DWORD old_cluster, old_size;
    FRESULT res = fat_entry_get(KERNEL_IMG_PATH, &old_cluster, &old_size);
    if (res != FR_OK) {
        return res;
    }

    PROMOTE_STEP("create-old-name");
    FIL fp;
    res = f_open(&fp, OLD_KERNEL_PATH, FA_WRITE | FA_CREATE_NEW);
    if (res != FR_OK) {
        return res;
    }
    res = f_close(&fp);
    if (res != FR_OK) {
        return res;
    }

    PROMOTE_STEP("name-old-kernel");
    res = fat_entry_repoint(&g_kernel_fs, VOL, OLD_KERNEL_PATH,
                            old_cluster, old_size);
    if (res != FR_OK) {
        return res;
    }

    PROMOTE_STEP("SWITCH");
    return fat_entry_repoint(&g_kernel_fs, VOL, KERNEL_IMG_PATH,
                             new_cluster, new_size);
}

static int promote_mounted(void)
{
    bool already = false;
    PROMOTE_STEP("clean-up-earlier-cut");
    FRESULT res = finish_cut_promote(&already);
    if (res != FR_OK) {
        shell_printf("promote: cannot clean up after a cut promote (rc=%d)\n",
                     res);
        return -1;
    }
    if (already) {
        shell_puts("promote: an earlier promote had already switched kernels "
                   "before it lost power; cleaned up after it. Nothing else "
                   "is staged.\n");
        return 0;
    }

    DWORD cluster, size;
    res = fat_entry_get(TRYBOOT_IMG_PATH, &cluster, &size);
    if (res == FR_NO_FILE) {
        shell_puts("promote: no tryboot.img staged\n");
        return -1;
    }
    if (res != FR_OK) {
        shell_printf("promote: cannot open tryboot.img (rc=%d)\n", res);
        return -1;
    }
    if (verify_staged_image("promote", cluster, size) != 0) {
        return -1;
    }

    if (fat_file_exists(KERNEL_IMG_PATH)) {
        res = switch_kernel(cluster, size);
    } else {
        /* Nothing to lose: the card has no kernel yet. */
        PROMOTE_STEP("rename-first-kernel");
        res = f_rename(TRYBOOT_IMG_PATH, KERNEL_IMG_PATH);
    }
    if (res != FR_OK) {
        shell_printf("promote: failed (rc=%d). kernel_2712.img is still a "
                     "complete kernel, normally the old one; run "
                     "`kernel promote` again.\n", res);
        return -1;
    }

    /* The switch is on the card. Drop the staged names, then free the old
     * kernel. A failure here leaves names for the next stage, promote or
     * rollback to clear, and the new kernel in place. */
    PROMOTE_STEP("clean-up");
    res = remove_name(TRYBOOT_IMG_PATH);
    if (res == FR_OK) {
        res = f_unlink(TRYBOOT_SHA_PATH);
    }
    if (res == FR_OK || res == FR_NO_FILE) {
        res = remove_name(OLD_KERNEL_PATH);
    }
    if (res != FR_OK) {
        shell_printf("promote: warning, cleanup failed (rc=%d); run "
                     "`kernel rollback` to finish it\n", res);
    }
    shell_puts("promote: tryboot.img → kernel_2712.img\n");
    return 0;
}

static int cmd_kernel_promote(int argc, char *argv[])
{
    (void)argc; (void)argv;

    if (boot_volume_mount() < 0) {
        shell_puts("promote: boot volume unavailable\n");
        return -1;
    }
#if defined(CONFIG_PROMOTE_STRETCH_MS)
    g_promote_write = 0;
    shell_puts("[promote-cut] BEGIN\n");
#endif
    int rc = promote_mounted();
    PROMOTE_STEP(NULL);
#if defined(CONFIG_PROMOTE_STRETCH_MS)
    shell_puts("[promote-cut] END\n");
#endif
    boot_volume_unmount();
    return rc;
}

/* ---- subcommand: rollback ---- */

static int cmd_kernel_rollback(int argc, char *argv[])
{
    (void)argc; (void)argv;

    if (boot_volume_mount() < 0) {
        shell_puts("rollback: boot volume unavailable\n");
        return -1;
    }

    bool promoted;
    FRESULT res = finish_cut_promote(&promoted);
    if (res != FR_OK) {
        shell_printf("rollback: cannot clean up after a cut promote (rc=%d)\n",
                     res);
        boot_volume_unmount();
        return -1;
    }

    /* Rollback succeeds when nothing is staged. A name that could not be
     * removed is an error: it may share another file's clusters. */
    bool had_img = fat_file_exists(TRYBOOT_IMG_PATH);
    FRESULT res_img = remove_name(TRYBOOT_IMG_PATH);
    FRESULT res_sha = f_unlink(TRYBOOT_SHA_PATH);

    boot_volume_unmount();

#if defined(PLATFORM_RASPI5)
    /* Clear the firmware tryboot flag in case `kernel activate` was
     * already called but the user changed their mind before the
     * actual reboot fired. Best-effort. */
    int mb = bcm_mailbox_set_reboot_flags(0);
    if (mb != 0) {
        shell_printf("rollback: warning — clearing tryboot flag failed "
                     "(rc=%d)\n", mb);
    }
#endif

    if (res_img != FR_OK) {
        shell_printf("rollback: cannot remove tryboot.img (rc=%d)\n", res_img);
        return -1;
    }
    if (promoted) {
        shell_puts("rollback: an earlier promote had already switched to the "
                   "staged kernel; cleared what it left behind\n");
    } else if (had_img || res_sha == FR_OK) {
        shell_puts("rollback: cleared staged image\n");
    } else {
        shell_puts("rollback: nothing was staged\n");
    }
    return 0;
}

/* ---- top-level dispatch ---- */

static int cmd_kernel(int argc, char *argv[])
{
    if (argc < 2) {
        shell_puts("usage: kernel <status|stage|activate|promote|rollback>\n");
        return -1;
    }
    const char *sub = argv[1];
    int sub_argc = argc - 2;
    char **sub_argv = argv + 2;

    if (strcmp(sub, "status") == 0) {
        return cmd_kernel_status(sub_argc, sub_argv);
    }
    if (strcmp(sub, "stage") == 0) {
        return cmd_kernel_stage(sub_argc, sub_argv);
    }
    if (strcmp(sub, "activate") == 0) {
        return cmd_kernel_activate(sub_argc, sub_argv);
    }
    if (strcmp(sub, "promote") == 0) {
        return cmd_kernel_promote(sub_argc, sub_argv);
    }
    if (strcmp(sub, "rollback") == 0) {
        return cmd_kernel_rollback(sub_argc, sub_argv);
    }
    shell_printf("kernel: unknown subcommand `%s`\n", sub);
    return -1;
}

static const shell_cmd_t kernel_commands[] = {
    /* mutates=true so the dispatcher serializes concurrent admin
     * sessions — `kernel stage`/promote/rollback all touch the
     * shared SD-card state machine. `kernel status` is read-only
     * but rides under the same name; the cost of serialisation is
     * negligible for an admin command. */
    { "kernel", cmd_kernel,
      "Manage staged / active boot kernel (status/stage/activate/promote/rollback)",
      true, SHELL_CAT_HARDWARE },
};

void kernel_cmd_register_shell(void)
{
#if defined(CONFIG_PROMOTE_STRETCH_MS)
    uart_printf(STRETCH_NOTE);
#endif
    for (size_t i = 0;
         i < sizeof(kernel_commands) / sizeof(kernel_commands[0]); i++) {
        shell_register_command(&kernel_commands[i]);
    }
}
