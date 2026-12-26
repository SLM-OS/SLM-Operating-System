/* SD card source of the SLM weight pager. See slm_pager_sd.h. */

#include "slm_pager_sd.h"
#include "blkdev.h"
#include "boot_fat.h"
#include "boot_media.h"
#include "pmm.h"
#include "slm_ffi.h"
#include "string.h"
#include "uart.h"

#define SECTOR 512u

/* Sectors [first, next extent's first) of the file are at `lba` and up. */
struct extent {
    uint32_t first;
    uint32_t lba;
};

#define EXTENT_PAGES 4u
#define MAX_EXTENTS  ((EXTENT_PAGES * PAGE_SIZE) / sizeof(struct extent))

struct sd_file {
    struct extent *extents;
    uint32_t count;
    uint64_t size;
};

static struct blkdev *sd_dev;
static struct sd_file files[SLM_PAGER_SLOTS];
/* For the part of a sector at the end of a file. */
static uint8_t sector_buf[SECTOR] __attribute__((aligned(64)));

/* Walk the open file's cluster chain. NULL, or why it can't be mapped. */
static const char *map_file(FATFS *fs, FIL *fp, struct sd_file *f)
{
    const uint64_t cluster = (uint64_t)fs->csize * SECTOR;
    for (uint64_t at = 0; at < f->size; at += cluster) {
        /* At the end of a cluster FatFs has it as the current one. */
        uint64_t end = at + cluster < f->size ? at + cluster : f->size;
        if (f_lseek(fp, (FSIZE_t)end) != FR_OK || f_tell(fp) != (FSIZE_t)end) {
            return "can't follow the file's clusters";
        }
        uint32_t first = (uint32_t)(at / SECTOR);
        uint32_t lba = (uint32_t)(fs->database + (LBA_t)(fp->clust - 2u) * fs->csize);
        if (f->count > 0) {
            const struct extent *last = &f->extents[f->count - 1u];
            if (lba == last->lba + (first - last->first)) {
                continue;
            }
        }
        if (f->count == MAX_EXTENTS) {
            return "the file is in too many pieces";
        }
        f->extents[f->count++] = (struct extent){ .first = first, .lba = lba };
    }
    return NULL;
}

static const char *open_file(FATFS *fs, const char *path, uint32_t slot, uint64_t *seq)
{
    struct sd_file *f = &files[slot];
    uint64_t size = 0;
    if (rust_slm_pager_model(slot, &size, seq) != 0) {
        return "no model in that slot";
    }
    FIL fp;
    if (f_open(&fp, path, FA_READ) != FR_OK) {
        return "can't open the file";
    }
    const char *why = NULL;
    if ((uint64_t)f_size(&fp) != size) {
        why = "the file's size is not the loaded model's";
    } else {
        f->extents = pmm_alloc_pages(EXTENT_PAGES);
        f->size = size;
        why = f->extents ? map_file(fs, &fp, f) : "out of memory";
    }
    (void)f_close(&fp);
    return why;
}

int slm_pager_sd_open(const char *const path[SLM_PAGER_SLOTS],
                      uint64_t seq[SLM_PAGER_SLOTS], char *why, size_t why_len)
{
    slm_pager_sd_close();
    /* The pager's own reference: it reads the card's sectors until it is
     * closed, long after the session below has ended. */
    struct blkdev *dev = boot_media_acquire();
    if (!dev) {
        uart_snprintf(why, why_len, "no SD card on this board");
        return -1;
    }
    if (dev->block_size != SECTOR) {
        boot_media_release(dev);
        uart_snprintf(why, why_len, "the SD card's blocks are not 512 bytes");
        return -1;
    }
    sd_dev = dev;

    int rc = 0;
    struct boot_fat_volume vol;
    if (boot_fat_session_begin(BOOT_FAT_NORMAL, &vol) != BOOT_FAT_OK) {
        uart_snprintf(why, why_len, "no FAT volume on the SD card");
        slm_pager_sd_close();
        return -1;
    }
    for (uint32_t i = 0; rc == 0 && i < SLM_PAGER_SLOTS; i++) {
        seq[i] = 0;
        if (!path[i]) {
            continue;
        }
        const char *err = open_file(vol.fs, path[i], i, &seq[i]);
        if (err) {
            uart_snprintf(why, why_len, "%s (model %u): %s", path[i], (unsigned)i, err);
            rc = -1;
        }
    }
    (void)boot_fat_session_end();
    if (rc != 0) {
        slm_pager_sd_close();
    }
    return rc;
}

void slm_pager_sd_close(void)
{
    for (uint32_t i = 0; i < SLM_PAGER_SLOTS; i++) {
        if (files[i].extents) {
            pmm_free_pages(files[i].extents, EXTENT_PAGES);
        }
        files[i] = (struct sd_file){ 0 };
    }
    if (sd_dev) {
        boot_media_release(sd_dev);
        sd_dev = NULL;
    }
}

int32_t slm_pager_sd_read(uint32_t slot, uint64_t offset, uint8_t *dst, uint32_t len)
{
    if (slot >= SLM_PAGER_SLOTS || !sd_dev || files[slot].count == 0) {
        return -1;
    }
    const struct sd_file *f = &files[slot];
    if (offset > f->size || len > f->size - offset) {
        return -1;
    }
    while (len > 0) {
        uint32_t sector = (uint32_t)(offset / SECTOR);
        uint32_t skip = (uint32_t)(offset % SECTOR);
        uint32_t e = 0;
        while (e + 1u < f->count && f->extents[e + 1u].first <= sector) {
            e++;
        }
        uint32_t lba = f->extents[e].lba + (sector - f->extents[e].first);
        uint32_t n;
        if (skip == 0 && len >= SECTOR) {
            uint32_t sectors = len / SECTOR;
            if (e + 1u < f->count && sectors > f->extents[e + 1u].first - sector) {
                sectors = f->extents[e + 1u].first - sector;
            }
            if (sectors > 0xFFFFu) { /* one SD command */
                sectors = 0xFFFFu;
            }
            n = sectors * SECTOR;
            if (sd_dev->ops->read(sd_dev, lba, 0, dst, n) != BLKDEV_OK) {
                return -1;
            }
        } else {
            n = SECTOR - skip < len ? SECTOR - skip : len;
            if (sd_dev->ops->read(sd_dev, lba, 0, sector_buf, SECTOR) != BLKDEV_OK) {
                return -1;
            }
            memcpy(dst, sector_buf + skip, n);
        }
        dst += n;
        offset += n;
        len -= n;
    }
    return 0;
}

uint32_t slm_pager_sd_extents(uint32_t slot)
{
    return slot < SLM_PAGER_SLOTS ? files[slot].count : 0;
}
