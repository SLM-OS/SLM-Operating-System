/*
 * boot_fat.c - the one way to use FatFs volume "0:" (#802). See boot_fat.h.
 */

#include "../include/boot_fat.h"

#include "../include/blkdev.h"
#include "../include/boot_media.h"
#include "../include/debug.h"
#include "../include/fat32.h"
#include "../include/fs_lock.h"
#include "../include/task.h"

#define BOOT_FAT_VOL    "0:"
#define BOOT_FAT_SECTOR 512u    /* what diskio.c is built for */

enum boot_fat_state {
    BOOT_FAT_FREE = 0,
    BOOT_FAT_HELD,
};

/* `lock` protects the rest. The boot code (no current task) skips it: it runs
 * alone (fs_lock.h). */
static struct {
    pi_mutex_t          lock;
    enum boot_fat_state state;
    struct task        *holder;     /* NULL: the boot code */
    struct blkdev      *card;
    FATFS               fs;
} g_vol = { .lock = PI_MUTEX_INIT };

/* ---- BOOT_FAT_ORDERED: a sync after every write ---- */

static int ordered_read(struct blkdev *dev, uint32_t block, uint32_t off,
                        void *buffer, uint32_t size)
{
    (void)dev;
    return g_vol.card->ops->read(g_vol.card, block, off, buffer, size);
}

static int ordered_prog(struct blkdev *dev, uint32_t block, uint32_t off,
                        const void *buffer, uint32_t size)
{
    (void)dev;
    struct blkdev *card = g_vol.card;
    int rc = card->ops->prog(card, block, off, buffer, size);
    return rc == BLKDEV_OK && card->ops->sync ? card->ops->sync(card) : rc;
}

static const struct blkdev_ops ordered_ops = {
    .read = ordered_read,
    .prog = ordered_prog,
};

static struct blkdev g_ordered_dev;

/* ---- Sessions ---- */

bool boot_fat_session_held(void)
{
    /* A task reads the state only when it holds the lock. */
    if (task_current() && !pi_mutex_held_by_self(&g_vol.lock)) {
        return false;
    }
    return g_vol.state == BOOT_FAT_HELD && g_vol.holder == task_current();
}

static void teardown(void)
{
    /* Also after a failed mount: FatFs keeps the FATFS registered then. */
    (void)f_mount(NULL, BOOT_FAT_VOL, 0);
    fatfs_disk_detach();
    boot_media_release(g_vol.card);
    g_vol.card = NULL;
    g_vol.holder = NULL;
    g_vol.state = BOOT_FAT_FREE;
}

static enum boot_fat_status setup(enum boot_fat_mode mode)
{
    struct blkdev *card = boot_media_acquire();
    if (!card) {
        return BOOT_FAT_NO_MEDIA;
    }
    g_vol.state = BOOT_FAT_HELD;
    g_vol.holder = task_current();
    g_vol.card = card;

    FRESULT res = FR_NO_FILESYSTEM;
    if (card->block_size == BOOT_FAT_SECTOR) {
        struct blkdev *dev = card;
        if (mode == BOOT_FAT_ORDERED) {
            g_ordered_dev = *card;
            g_ordered_dev.ops = &ordered_ops;
            dev = &g_ordered_dev;
        }
        fatfs_disk_attach(dev);
        res = f_mount(&g_vol.fs, BOOT_FAT_VOL, 1);
    }
    if (res == FR_OK) {
        return BOOT_FAT_OK;
    }
    teardown();
    /* A failed read is FR_DISK_ERR, not "no file system". */
    return res == FR_NO_FILESYSTEM ? BOOT_FAT_NO_VOLUME : BOOT_FAT_CARD_ERROR;
}

enum boot_fat_status boot_fat_session_begin(enum boot_fat_mode mode,
                                            struct boot_fat_volume *vol)
{
    *vol = (struct boot_fat_volume){ 0 };
    if (boot_fat_session_held()) {
        ERROR("boot FAT volume: begin inside a session, from %p",
              __builtin_return_address(0));
        return BOOT_FAT_NESTED;
    }
    fs_lock(&g_vol.lock);
    if (g_vol.state != BOOT_FAT_FREE) {     /* only the boot code skips the lock */
        fs_unlock(&g_vol.lock);
        ERROR("boot FAT volume: the boot code never ended its session");
        return BOOT_FAT_NESTED;
    }
    enum boot_fat_status st = setup(mode);
    if (st != BOOT_FAT_OK) {
        fs_unlock(&g_vol.lock);
        return st;
    }
    vol->fs = &g_vol.fs;
    vol->card = g_vol.card;
    return BOOT_FAT_OK;
}

bool boot_fat_session_end(void)
{
    if (!boot_fat_session_held()) {
        ERROR("boot FAT volume: end by a caller that does not hold it, from %p",
              __builtin_return_address(0));
        return false;
    }
    teardown();
    fs_unlock(&g_vol.lock);
    return true;
}
