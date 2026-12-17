/*
 * files_mount.c - /mnt/files at boot: SD card store or RAM disk (#1551)
 */

#include "../include/files_mount.h"

#include "../include/blkdev.h"
#include "../include/blob_autoload.h"
#include "../include/boot_media.h"
#include "../include/debug.h"
#include "../include/help.h"
#include "../include/littlefs_slm.h"
#include "../include/littlefs_vfs.h"
#include "../include/persistent_lfs_store.h"
#include "../include/ramdisk.h"
#include "../include/string.h"

#define FILES_PATH "/mnt/files"

/* ---- The store on the SD card ---- */

static enum plfs_status mount_existing(const char *name, struct files_store *out)
{
    struct blkdev *dev;
    int err;

    enum plfs_status st = persistent_lfs_store_open(name, &dev);
    if (st != PLFS_OK) {
        return st;
    }
    struct lfs_mount *mnt = littlefs_mount_err(dev, false, &err);
    if (!mnt) {
        const uint32_t read_errors = persistent_lfs_store_read_errors(dev);
        persistent_lfs_store_destroy(dev);
        if (err == LFS_ERR_NOMEM) {
            return PLFS_NO_MEMORY;
        }
        if (read_errors != 0) {
            return PLFS_CARD_ERROR;
        }
        WARN(FILES_PATH ": the store on the SD card does not mount (LittleFS error %d)", err);
        return PLFS_DAMAGED;
    }
    out->dev = dev;
    out->mnt = mnt;
    out->created = false;
    return PLFS_OK;
}

static enum plfs_status mount_new(const char *name, struct files_store *out)
{
    struct blkdev *dev;
    int err;

    enum plfs_status st = persistent_lfs_store_create(name, &dev);
    if (st != PLFS_OK) {
        return st;
    }
    struct lfs_mount *mnt = littlefs_mount_err(dev, true, &err);
    if (!mnt) {
        persistent_lfs_store_destroy(dev);
        return PLFS_NO_MEMORY;  /* the store is RAM only here */
    }
    out->dev = dev;
    out->mnt = mnt;
    out->created = true;
    return PLFS_OK;
}

bool files_store_mount(const char *name, struct files_store *out)
{
    enum plfs_status st;

    memset(out, 0, sizeof(*out));
    for (;;) {
        st = mount_existing(name, out);
        if (st == PLFS_CARD_ERROR || st == PLFS_DAMAGED) {
            /* Read everything from the card again. Only a store that is
             * damaged both times, with no card error, counts as damaged. */
            const enum plfs_status first = st;
            st = mount_existing(name, out);
            if (st == PLFS_DAMAGED && first != PLFS_DAMAGED) {
                st = PLFS_CARD_ERROR;
            }
        }
        if (st != PLFS_DAMAGED) {
            break;
        }
        char kept[40];
        ERROR(FILES_PATH ": " PERSISTENT_LFS_STORE_PATH " IS DAMAGED and cannot be read");
        st = persistent_lfs_store_set_aside(kept, sizeof(kept));
        if (st != PLFS_OK) {
            ERROR(FILES_PATH ": the damaged store stays where it is (%s)",
                  persistent_lfs_status_str(st));
            break;
        }
        ERROR(FILES_PATH ": the damaged store is kept as %s", kept);
        /* Round again: an old build may have left a backup image. Ends
         * because each round uses up one of the names. */
    }
    if (st == PLFS_NOT_FOUND) {
        WARN(FILES_PATH ": no store on the SD card, starting a new, EMPTY one");
        st = mount_new(name, out);
    }
    if (st == PLFS_OK && !out->created) {
        st = persistent_lfs_store_commit(out->dev);
        if (st != PLFS_OK) {
            files_store_unmount(out);
        }
    }
    if (st == PLFS_OK) {
        out->on_card = true;
        return true;
    }
    if (st == PLFS_NO_MEDIA) {
        INFO(FILES_PATH ": %s", persistent_lfs_status_str(st));
    } else {
        WARN(FILES_PATH ": the SD card store is not used: %s", persistent_lfs_status_str(st));
    }
    return false;
}

void files_store_commit(struct files_store *fs)
{
    if (!fs->created) {
        return;
    }
    enum plfs_status st = persistent_lfs_store_commit(fs->dev);
    if (st == PLFS_OK) {
        INFO(FILES_PATH ": new store saved as " PERSISTENT_LFS_STORE_PATH);
    } else {
        WARN(FILES_PATH ": the new store could not be saved (%s); files written "
             "now are LOST at power-off", persistent_lfs_status_str(st));
    }
}

void files_store_unmount(struct files_store *fs)
{
    if (fs->mnt) {
        (void)littlefs_unmount(fs->mnt);
    }
    persistent_lfs_store_destroy(fs->dev);
    memset(fs, 0, sizeof(*fs));
}

/* ---- Sync ---- */

static struct files_store g_files;      /* what is mounted on /mnt/files */

/* How long a sync waits for another task's file operation. Longer than the
 * longest real one: closing a file that nearly fills the store. */
#define FILES_SYNC_WAIT_MS     30000u
/* The unmount in a shutdown comes after a sync with freeze: everything is
 * saved, so it can be left out when a reader does not finish. */
#define FILES_UNMOUNT_WAIT_MS  2000u

#if defined(ENABLE_BOOT_TESTS)
uint32_t files_sync_wait_ms_for_test;
#endif

static uint32_t sync_wait_ms(void)
{
#if defined(ENABLE_BOOT_TESTS)
    if (files_sync_wait_ms_for_test != 0) {
        return files_sync_wait_ms_for_test;
    }
#endif
    return FILES_SYNC_WAIT_MS;
}

enum files_sync_status files_store_sync(struct files_store *fs, bool freeze,
                                        const char **why)
{
    *why = NULL;
    if (fs->mnt) {
        if (fs->on_card && !persistent_lfs_store_is_committed(fs->dev)) {
            *why = "the store could not be saved to the SD card at boot";
            return FILES_SYNC_FAILED;
        }
        const int rc = littlefs_sync(fs->mnt, freeze, sync_wait_ms());
        if (rc == LITTLEFS_ERR_BUSY) {
            *why = "another task's file operation in " FILES_PATH " does not end";
            return FILES_SYNC_FAILED;
        }
        if (rc != 0) {
            *why = "a write in " FILES_PATH " failed, now or since the last sync";
            return FILES_SYNC_FAILED;
        }
    }
    struct blkdev *card = boot_media_acquire();
    if (card) {
        int rc = card->ops->sync ? card->ops->sync(card) : BLKDEV_OK;
        boot_media_release(card);
        if (rc != BLKDEV_OK) {
            littlefs_thaw(fs->mnt);
            *why = "the SD card does not confirm its writes";
            return FILES_SYNC_FAILED;
        }
    }
    return fs->on_card ? FILES_SYNC_OK : FILES_SYNC_RAM;
}

enum files_sync_status files_sync(bool freeze, const char **why)
{
    return files_store_sync(&g_files, freeze, why);
}

void files_thaw(void)
{
    littlefs_thaw(g_files.mnt);
}

void files_unmount(void)
{
    if (g_files.mnt &&
        littlefs_unmount_timeout(g_files.mnt, FILES_UNMOUNT_WAIT_MS) == 0) {
        g_files.mnt = NULL;
    }
}

/* ---- Boot ---- */

static void write_boot_files(struct lfs_mount *mnt, bool fresh)
{
    extern int demo_init(void);
    extern int sched_hef_init(void);
    extern int user_hef_init(void);
    extern int mnist_digit_init(void);

    /* Standard layout for host tooling, runtime policy blobs, and
     * boot-managed copies. */
    (void)littlefs_mkdir(mnt, "/policies");
    (void)littlefs_mkdir(mnt, "/models");
    (void)littlefs_mkdir(mnt, "/autoload");

    if (fresh) {
        static const char hello[] = "Hello from SLM-OS LittleFS!\n";
        static const char readme[] =
            "SLM-OS LittleFS File System\n"
            "===========================\n"
            "This filesystem is persisted in " PERSISTENT_LFS_STORE_PATH "\n"
            "on the boot FAT volume when that storage is available.\n";
        (void)littlefs_put_file(mnt, "/hello.txt", hello, sizeof(hello) - 1);
        (void)littlefs_put_file(mnt, "/readme.txt", readme, sizeof(readme) - 1);
    }

    /* Refreshed at every boot, so the built-in commands also work on a store
     * written by another build. A file that is already right is not written. */
    if (help_init() == 0) {
        INFO("  Help system initialized (" FILES_PATH "/help/)");
    }
    (void)demo_init();
    (void)blob_autoload_init_files();
    /* Stubs unless the build embeds the files: the scheduler MLP .hef
     * (SCHEDULER_HEF_BLOB), a user .hef (USER_HEF_BLOB) and the MNIST test
     * digits (MNIST_DIGITS_DIR). */
    (void)sched_hef_init();
    (void)user_hef_init();
    (void)mnist_digit_init();
}

void files_init(void)
{
    struct files_store store = { 0 };
    struct lfs_mount *mnt = NULL;
    bool on_card = false;

#ifndef ENABLE_BOOT_TESTS
    /* A test kernel keeps the RAM disk: its suites write to /mnt/files and
     * rewrite the card. */
    if (files_store_mount("filesstore0", &store)) {
        if (littlefs_attach_at(FILES_PATH, store.dev, store.mnt) == 0) {
            mnt = store.mnt;
            on_card = true;
            if (blkdev_register(store.dev) != BLKDEV_OK) {
                WARN(FILES_PATH ": the store is mounted but not in the device list");
            }
            INFO("  " FILES_PATH " is on the SD card (" PERSISTENT_LFS_STORE_PATH ", %u MB)",
                 (unsigned)(blkdev_capacity(store.dev) / (1024u * 1024u)));
        } else {
            files_store_unmount(&store);
        }
    }
#endif

    if (!on_card) {
        struct blkdev *ramdisk = ramdisk_create_default("ramdisk0");
        if (ramdisk && blkdev_register(ramdisk) == BLKDEV_OK) {
            mnt = littlefs_mount_at(FILES_PATH, ramdisk, true);
        }
        if (!mnt) {
            WARN("Failed to create the " FILES_PATH " RAM disk");
            return;
        }
        store = (struct files_store){ .dev = ramdisk, .mnt = mnt };
        WARN(FILES_PATH " is a RAM disk (%u MB): its files are lost at power-off",
             (unsigned)(blkdev_capacity(ramdisk) / (1024u * 1024u)));
    }

    write_boot_files(mnt, !on_card || store.created);
    if (on_card) {
        files_store_commit(&store);
    }
    g_files = store;
}
