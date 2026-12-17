/*
 * persistent_lfs_store.c - /mnt/files on the FAT boot partition (#1551)
 *
 * See persistent_lfs_store.h for the design. Three rules hold it together:
 *
 *  1. Order. A sync writes every sector changed since the last one, waits
 *     for the card, and only then returns success. If it fails, the next
 *     change first has to get those sectors onto the card, so changes from
 *     two sync intervals never mix.
 *  2. Bounds. Every card write goes through the cluster map, which is built
 *     from the file's own chain and covers the file exactly.
 *  3. One-sector switches. A store gets its real name, and a damaged one
 *     loses it, by rewriting one directory sector.
 */

#include "../include/persistent_lfs_store.h"

#include "../include/blkdev.h"
#include "../include/boot_media.h"
#include "../include/debug.h"
#include "../include/fat32.h"
#include "../include/fs_lock.h"
#include "../include/kprintf.h"
#include "../include/pmm.h"
#include "../include/string.h"
#include "../include/timer.h"
#include "../lib/fatfs/ff.h"

#define PLFS_VOL             "0:"
#define PLFS_BLOCK_SIZE      4096u
#define PLFS_SECTOR          512u
#define PLFS_SECTORS_PER_BLK (PLFS_BLOCK_SIZE / PLFS_SECTOR)
/* Sectors in one card write. The card driver keeps interrupts off for one
 * command, so this bounds that time (#1594). */
#define PLFS_MAX_RUN         PLFS_SECTORS_PER_BLK
#define PLFS_ALL_SECTORS     0xFFu
#define PLFS_IO_TRIES        3

/* Files written by the first version of this store (April 2026): the image
 * was rewritten through a temporary file, and later changes went to a delta
 * file that holds one block range. */
#define PLFS_OLD_BAK_PATH       "0:/slmstore/files.lfs.bak"
#define PLFS_OLD_TMP_PATH       "0:/slmstore/files.lfs.tmp"
#define PLFS_OLD_DELTA_PATH     "0:/slmstore/files.lfs.delta"
#define PLFS_OLD_DELTA_TMP_PATH "0:/slmstore/files.lfs.delta.tmp"
#define PLFS_OLD_DELTA_BAK_PATH "0:/slmstore/files.lfs.delta.bak"
#define PLFS_OLD_DELTA_MAGIC    0x3146444Cu /* "LDF1" */

struct plfs_old_delta_header {
    uint32_t magic;
    uint32_t image_bytes;
    uint32_t block_size;
    uint32_t first_block;
    uint32_t block_count;
    uint32_t reserved[3];
};

struct plfs_priv {
    struct blkdev *card;        /* boot media, held while the store exists */
    uint8_t  *data;             /* RAM copy of the image */
    uint8_t  *valid;            /* per block: one bit per loaded sector */
    uint8_t  *dirty;            /* per block: one bit per changed sector */
    uint32_t *cluster_lba;      /* first card sector of each file cluster */
    size_t    image_bytes;
    size_t    data_pages;
    size_t    meta_pages;
    size_t    map_pages;
    uint32_t  clusters;
    uint32_t  cluster_sectors;
    uint32_t  dirty_lo, dirty_hi; /* dirty blocks are within [lo, hi) */
    uint32_t  read_errors;
    uint32_t  reads;            /* card reads for block data */
    bool      committed;
    bool      created;          /* the file is still files.new */
    bool      old_delta;        /* a delta is merged in RAM, not on the card */
    bool      old_bak_name;     /* files.lfs.bak is a second name of the store */
    bool      sync_failed;
    pi_mutex_t lock;            /* fs_lock.h: held across card I/O */
};

struct plfs_alloc {
    struct blkdev    dev;
    struct plfs_priv priv;
};

static size_t g_create_bytes = PERSISTENT_LFS_STORE_BYTES;
static bool g_test_fail_alloc;
static uint64_t g_max_io;           /* longest card command, timer counts */

void persistent_lfs_store_test_set_size(size_t bytes)
{
    g_create_bytes = bytes ? bytes : PERSISTENT_LFS_STORE_BYTES;
}

void persistent_lfs_store_test_fail_alloc(bool fail)
{
    g_test_fail_alloc = fail;
}

const char *persistent_lfs_status_str(enum plfs_status st)
{
    switch (st) {
    case PLFS_OK:         return "ok";
    case PLFS_NO_MEDIA:   return "no SD card with a FAT partition";
    case PLFS_NOT_FOUND:  return "no store on the card";
    case PLFS_CARD_ERROR: return "SD card I/O error";
    case PLFS_DAMAGED:    return "store file has a wrong size or cluster chain";
    case PLFS_NO_SPACE:   return "not enough free space on the SD card";
    case PLFS_NO_MEMORY:  return "out of memory";
    case PLFS_BAD_LIMIT:  return "too many damaged stores already kept";
    }
    return "unknown";
}

/* ---- Card I/O ---- */

static void note_io_time(uint64_t start)
{
    const uint64_t t = timer_get_count() - start;
    if (t > g_max_io) {
        g_max_io = t;
    }
}

static int card_read(struct blkdev *card, uint32_t lba, void *buf, uint32_t sectors)
{
    int rc = BLKDEV_ERR_IO;
    for (int i = 0; i < PLFS_IO_TRIES && rc != BLKDEV_OK; i++) {
        const uint64_t start = timer_get_count();
        rc = card->ops->read(card, lba, 0, buf, sectors * PLFS_SECTOR);
        note_io_time(start);
    }
    return rc;
}

static int card_write(struct blkdev *card, uint32_t lba, const void *buf,
                      uint32_t sectors, int tries)
{
    int rc = BLKDEV_ERR_IO;
    for (int i = 0; i < tries && rc != BLKDEV_OK; i++) {
        const uint64_t start = timer_get_count();
        rc = card->ops->prog(card, lba, 0, buf, sectors * PLFS_SECTOR);
        note_io_time(start);
    }
    return rc;
}

static int card_sync(struct blkdev *card)
{
    return card->ops->sync ? card->ops->sync(card) : BLKDEV_OK;
}

/* Card sector of a file sector. False when the file does not have it. */
static bool file_lba(const struct plfs_priv *p, uint32_t sector, uint32_t *lba)
{
    uint32_t c = sector / p->cluster_sectors;
    if (sector >= p->image_bytes / PLFS_SECTOR || c >= p->clusters) {
        return false;
    }
    *lba = p->cluster_lba[c] + sector % p->cluster_sectors;
    return true;
}

/* Length of the run at file sector `s`, up to `max`, that is contiguous on
 * the card. Stores the first card sector in *lba; 0 when out of bounds. */
static uint32_t card_run(const struct plfs_priv *p, uint32_t s, uint32_t max,
                         uint32_t *lba)
{
    uint32_t n = 0, next;

    if (!file_lba(p, s, lba)) {
        return 0;
    }
    do {
        n++;
    } while (n < max && file_lba(p, s + n, &next) && next == *lba + n);
    return n;
}

/* ---- Block device operations (under priv->lock) ---- */

/* Bits of the sectors that a byte range inside a block touches. */
static uint8_t sector_mask(uint32_t off, uint32_t size)
{
    uint8_t mask = 0;
    for (uint32_t s = off / PLFS_SECTOR; s <= (off + size - 1) / PLFS_SECTOR; s++) {
        mask |= (uint8_t)(1u << s);
    }
    return mask;
}

/* Bring the given sectors of a block into RAM. Only those: the search for free
 * blocks needs one pointer out of every second block in use (#1594). */
static int load_sectors(struct plfs_priv *p, uint32_t block, uint8_t sectors)
{
    uint32_t i = 0;

    while (i < PLFS_SECTORS_PER_BLK) {
        uint32_t lba, n = 0;
        while (i + n < PLFS_SECTORS_PER_BLK &&
               (sectors & ~p->valid[block] & (1u << (i + n)))) {
            n++;
        }
        if (n == 0) {
            i++;
            continue;
        }
        const uint32_t s = block * PLFS_SECTORS_PER_BLK + i;
        n = card_run(p, s, n, &lba);
        p->reads++;
        if (n == 0 ||
            card_read(p->card, lba, p->data + (size_t)s * PLFS_SECTOR, n) != BLKDEV_OK) {
            p->read_errors++;
            return BLKDEV_ERR_IO;
        }
        p->valid[block] |= (uint8_t)(((1u << n) - 1u) << i);
        i += n;
    }
    return BLKDEV_OK;
}

static bool is_dirty(const struct plfs_priv *p, uint32_t sector)
{
    return (p->dirty[sector / PLFS_SECTORS_PER_BLK] >>
            (sector % PLFS_SECTORS_PER_BLK)) & 1u;
}

static void mark_dirty(struct plfs_priv *p, uint32_t block, uint8_t sectors)
{
    if (p->dirty_lo >= p->dirty_hi) {
        p->dirty_lo = block;
        p->dirty_hi = block + 1;
    } else if (block < p->dirty_lo) {
        p->dirty_lo = block;
    } else if (block >= p->dirty_hi) {
        p->dirty_hi = block + 1;
    }
    p->dirty[block] |= sectors;
}

/* Write the changed sectors and wait until the card has them. */
static int flush(struct plfs_priv *p)
{
    uint32_t s = p->dirty_lo * PLFS_SECTORS_PER_BLK;
    /* A card that just failed gets one try per call: every other user of the
     * files waits for this one, and a pulled card times out every time. */
    const int tries = p->sync_failed ? 1 : PLFS_IO_TRIES;
    const uint32_t end = p->dirty_hi * PLFS_SECTORS_PER_BLK;
    int rc = BLKDEV_OK;

    if (p->dirty_lo >= p->dirty_hi) {
        return BLKDEV_OK;
    }
    while (rc == BLKDEV_OK && s < end) {
        uint32_t lba, n = 0;
        if (!is_dirty(p, s)) {
            s++;
            continue;
        }
        while (n < PLFS_MAX_RUN && s + n < end && is_dirty(p, s + n)) {
            n++;
        }
        n = card_run(p, s, n, &lba);
        rc = n ? card_write(p->card, lba, p->data + (size_t)s * PLFS_SECTOR, n, tries)
               : BLKDEV_ERR_INVAL;
        s += n;
    }
    if (rc == BLKDEV_OK) {
        rc = card_sync(p->card);
    }
    if (rc != BLKDEV_OK) {
        if (!p->sync_failed) {
            ERROR("/mnt/files: writing to the SD card failed (%d); recent "
                  "changes are not saved", rc);
        }
        p->sync_failed = true;
        return BLKDEV_ERR_IO;
    }
    memset(p->dirty + p->dirty_lo, 0, p->dirty_hi - p->dirty_lo);
    p->dirty_lo = p->dirty_hi = 0;
    if (p->sync_failed) {
        WARN("/mnt/files: the SD card accepts writes again; changes are saved");
        p->sync_failed = false;
    }
    return BLKDEV_OK;
}

static int plfs_read(struct blkdev *dev, uint32_t block, uint32_t off,
                     void *buffer, uint32_t size)
{
    struct plfs_priv *p = dev->priv;
    int rc = BLKDEV_ERR_INVAL;

    fs_lock(&p->lock);
    if (block < dev->block_count && off <= PLFS_BLOCK_SIZE &&
        size <= PLFS_BLOCK_SIZE - off) {
        /* A small read is a pointer or a revision count, often the only thing
         * needed from its block. Anything larger goes on to the rest. */
        rc = size == 0 ? BLKDEV_OK :
             load_sectors(p, block, size < PLFS_SECTOR ? sector_mask(off, size)
                                                       : PLFS_ALL_SECTORS);
        if (rc == BLKDEV_OK) {
            memcpy(buffer, p->data + (size_t)block * PLFS_BLOCK_SIZE + off, size);
        }
    }
    fs_unlock(&p->lock);
    return rc;
}

static int plfs_prog(struct blkdev *dev, uint32_t block, uint32_t off,
                     const void *buffer, uint32_t size)
{
    struct plfs_priv *p = dev->priv;
    int rc = BLKDEV_ERR_INVAL;

    fs_lock(&p->lock);
    if (block < dev->block_count && off < PLFS_BLOCK_SIZE && size > 0 &&
        size <= PLFS_BLOCK_SIZE - off) {
        rc = p->sync_failed ? flush(p) : BLKDEV_OK;
        const uint8_t mask = sector_mask(off, size);
        /* Whole sectors are replaced, so their old content is not needed. */
        if (rc == BLKDEV_OK && (off % PLFS_SECTOR != 0 || size % PLFS_SECTOR != 0)) {
            rc = load_sectors(p, block, mask);
        }
        if (rc == BLKDEV_OK) {
            p->valid[block] |= mask;
            memcpy(p->data + (size_t)block * PLFS_BLOCK_SIZE + off, buffer, size);
            mark_dirty(p, block, mask);
        }
    }
    fs_unlock(&p->lock);
    return rc;
}

static int plfs_erase(struct blkdev *dev, uint32_t block)
{
    struct plfs_priv *p = dev->priv;
    int rc = BLKDEV_ERR_INVAL;

    fs_lock(&p->lock);
    if (block < dev->block_count) {
        rc = p->sync_failed ? flush(p) : BLKDEV_OK;
        if (rc == BLKDEV_OK) {
            memset(p->data + (size_t)block * PLFS_BLOCK_SIZE, 0xFF, PLFS_BLOCK_SIZE);
            p->valid[block] = PLFS_ALL_SECTORS;
            mark_dirty(p, block, PLFS_ALL_SECTORS);
        }
    }
    fs_unlock(&p->lock);
    return rc;
}

static int plfs_sync(struct blkdev *dev)
{
    struct plfs_priv *p = dev->priv;

    fs_lock(&p->lock);
    int rc = p->committed ? flush(p) : BLKDEV_OK;
    fs_unlock(&p->lock);
    return rc;
}

static const struct blkdev_ops plfs_ops = {
    .read = plfs_read,
    .prog = plfs_prog,
    .erase = plfs_erase,
    .sync = plfs_sync,
};

/* ---- FAT volume ---- */

static enum plfs_status from_fresult(FRESULT res)
{
    switch (res) {
    case FR_OK:            return PLFS_OK;
    case FR_NO_FILE:
    case FR_NO_PATH:       return PLFS_NOT_FOUND;
    case FR_NO_FILESYSTEM: return PLFS_NO_MEDIA;
    case FR_DENIED:        return PLFS_NO_SPACE;   /* f_mkdir, f_open: full */
    default:               return PLFS_CARD_ERROR;
    }
}

/*
 * The card as FatFs sees it here: every write is on the card before the next
 * one starts. FatFs orders its writes so that a cut between two of them does
 * little harm, but it syncs only at the end of an operation, and a card may
 * finish buffered writes in another order. f_mkdir() could then leave a
 * directory whose cluster is still marked free. One instance is enough:
 * FatFs has one volume.
 */
static struct blkdev *g_ordered_card;

static int ordered_read(struct blkdev *dev, uint32_t block, uint32_t off,
                        void *buffer, uint32_t size)
{
    (void)dev;
    return g_ordered_card->ops->read(g_ordered_card, block, off, buffer, size);
}

static int ordered_prog(struct blkdev *dev, uint32_t block, uint32_t off,
                        const void *buffer, uint32_t size)
{
    (void)dev;
    int rc = g_ordered_card->ops->prog(g_ordered_card, block, off, buffer, size);
    return rc == BLKDEV_OK ? card_sync(g_ordered_card) : rc;
}

static const struct blkdev_ops ordered_ops = {
    .read = ordered_read,
    .prog = ordered_prog,
};

static struct blkdev g_ordered_dev;

static enum plfs_status volume_open(struct blkdev *card, FATFS *fs)
{
    if (card->block_size != PLFS_SECTOR) {
        return PLFS_NO_MEDIA;
    }
    g_ordered_card = card;
    g_ordered_dev = *card;
    g_ordered_dev.ops = &ordered_ops;
    fatfs_disk_attach(&g_ordered_dev);
    FRESULT res = f_mount(fs, PLFS_VOL, 1);
    if (res != FR_OK) {
        (void)f_mount(NULL, PLFS_VOL, 0);
        fatfs_disk_detach();
    }
    return from_fresult(res);
}

static void volume_close(void)
{
    (void)f_mount(NULL, PLFS_VOL, 0);
    fatfs_disk_detach();
}

/*
 * Follow the file's cluster chain and record where each cluster is. The
 * chain must have exactly the clusters the size needs: a short, long,
 * looping or out-of-range chain is damage, and no write may follow it.
 */
static enum plfs_status map_chain(struct plfs_priv *p, const FATFS *fs, DWORD cluster)
{
    const uint32_t entry_bytes = fs->fs_type == FS_FAT32 ? 4u : 2u;
    const uint32_t per_sector = PLFS_SECTOR / entry_bytes;
    uint32_t loaded = 0;        /* FAT sector in buf; 0 is never one */
    uint8_t buf[PLFS_SECTOR];

    if (fs->fs_type != FS_FAT32 && fs->fs_type != FS_FAT16) {
        return PLFS_NO_MEDIA;   /* FAT12: no real boot card */
    }
    for (uint32_t i = 0; i < p->clusters; i++) {
        uint32_t next = 0;
        if (cluster < 2 || cluster >= fs->n_fatent) {
            return PLFS_DAMAGED;
        }
        p->cluster_lba[i] = (uint32_t)fs->database +
                            ((uint32_t)cluster - 2u) * fs->csize;

        uint32_t sector = (uint32_t)fs->fatbase + (uint32_t)cluster / per_sector;
        if (sector != loaded) {
            if (card_read(p->card, sector, buf, 1) != BLKDEV_OK) {
                return PLFS_CARD_ERROR;
            }
            loaded = sector;
        }
        memcpy(&next, buf + ((uint32_t)cluster % per_sector) * entry_bytes, entry_bytes);
        next &= 0x0FFFFFFFu;
        cluster = next;
    }
    /* End-of-chain marks: FFF8h and up, or 0FFFFFF8h and up. */
    uint32_t eoc = entry_bytes == 4u ? 0x0FFFFFF8u : 0xFFF8u;
    return cluster >= eoc ? PLFS_OK : PLFS_DAMAGED;
}

/*
 * Rename a file inside its directory by rewriting the name in its 8.3
 * directory entry: one sector, so a power cut leaves the old name or the
 * new one. f_rename() writes a second entry first, and a cut then leaves
 * two names for one cluster chain. Needs an open volume; FatFs's cached
 * directory sector is stale afterwards, so the caller closes it.
 */
static enum plfs_status rename_entry(struct blkdev *card, FATFS *fs, const char *path,
                                     const char old_name[11],
                                     const char *new_path, const char new_name[11])
{
    FIL fp;
    FILINFO fno;
    uint8_t buf[PLFS_SECTOR], check[PLFS_SECTOR];

    FRESULT res = f_stat(new_path, &fno);
    if (res != FR_NO_FILE) {
        return res == FR_OK ? PLFS_BAD_LIMIT : from_fresult(res);
    }
    res = f_open(&fp, path, FA_READ);
    if (res != FR_OK) {
        return from_fresult(res);
    }
    const uint32_t sector = (uint32_t)fp.dir_sect;
    const uint32_t off = (uint32_t)(fp.dir_ptr - fs->win);
    (void)f_close(&fp);

    if (off > PLFS_SECTOR - 32u || card_read(card, sector, buf, 1) != BLKDEV_OK ||
        memcmp(buf + off, old_name, 11) != 0) {
        return PLFS_CARD_ERROR;
    }
    memcpy(buf + off, new_name, 11);
    buf[off + 12] = 0x18;       /* show name and extension in lower case */
    if (card_write(card, sector, buf, 1, PLFS_IO_TRIES) != BLKDEV_OK ||
        card_sync(card) != BLKDEV_OK ||
        card_read(card, sector, check, 1) != BLKDEV_OK ||
        memcmp(buf, check, sizeof(buf)) != 0) {
        return PLFS_CARD_ERROR;
    }
    return PLFS_OK;
}

/* Start cluster of a file, 0 for an empty one. PLFS_NOT_FOUND and a card
 * error stay apart: the caller may delete what it takes for a leftover. */
static enum plfs_status start_cluster(const char *path, DWORD *cluster)
{
    FIL fp;

    *cluster = 0;
    FRESULT res = f_open(&fp, path, FA_READ);
    if (res == FR_OK) {
        *cluster = fp.obj.sclust;
        (void)f_close(&fp);
    }
    return from_fresult(res);
}

/*
 * Remove one of two names for the same clusters: mark its directory entry as
 * deleted, in one sector write, and leave the cluster chain alone. Changes
 * FatFs's copy of the sector too, so that a later f_unlink() does not write
 * the name back. The long-name entries in front of it stay; without their
 * 8.3 entry every FAT driver skips them.
 */
static enum plfs_status drop_name(struct blkdev *card, FATFS *fs, const char *path)
{
    FIL fp;

    FRESULT res = f_open(&fp, path, FA_READ);
    if (res != FR_OK) {
        return from_fresult(res);
    }
    BYTE *entry = fp.dir_ptr;
    const LBA_t sector = fp.dir_sect;
    (void)f_close(&fp);
    if (fs->winsect != sector) {
        return PLFS_CARD_ERROR;
    }
    entry[0] = 0xE5;
    return card_write(card, (uint32_t)sector, fs->win, 1, PLFS_IO_TRIES) == BLKDEV_OK &&
           card_sync(card) == BLKDEV_OK ? PLFS_OK : PLFS_CARD_ERROR;
}

/* ---- Files of the April 2026 format ---- */

/* Merge a delta file into the RAM copy. PLFS_NOT_FOUND when there is none
 * or its content does not fit the image; a card error must stay apart from
 * that, because the caller would go on to an older delta. */
static enum plfs_status old_delta_load(struct plfs_priv *p, const char *path)
{
    struct plfs_old_delta_header h;
    const uint32_t blocks = (uint32_t)(p->image_bytes / PLFS_BLOCK_SIZE);
    enum plfs_status st = PLFS_NOT_FOUND;
    FIL fp;
    UINT got = 0;

    FRESULT res = f_open(&fp, path, FA_READ);
    if (res != FR_OK) {
        return from_fresult(res);
    }
    res = f_read(&fp, &h, sizeof(h), &got);
    if (res == FR_OK && got == sizeof(h) &&
        h.magic == PLFS_OLD_DELTA_MAGIC && h.image_bytes == p->image_bytes &&
        h.block_size == PLFS_BLOCK_SIZE && h.block_count != 0 &&
        h.first_block < blocks && h.block_count <= blocks - h.first_block &&
        f_size(&fp) == sizeof(h) + (FSIZE_t)h.block_count * PLFS_BLOCK_SIZE) {
        for (uint32_t i = 0; res == FR_OK && i < h.block_count; i++) {
            const uint32_t b = h.first_block + i;
            res = f_read(&fp, p->data + (size_t)b * PLFS_BLOCK_SIZE,
                         PLFS_BLOCK_SIZE, &got);
            if (res == FR_OK && got != PLFS_BLOCK_SIZE) {
                res = FR_INT_ERR;
            }
            p->valid[b] = PLFS_ALL_SECTORS;
            mark_dirty(p, b, PLFS_ALL_SECTORS);
        }
        st = PLFS_OK;
    }
    (void)f_close(&fp);
    return res == FR_OK ? st : PLFS_CARD_ERROR;
}

/*
 * The delta is in the image now, so delete it and the other leftovers. An
 * interrupted f_rename() of the old code can have left two names for one
 * chain. Of such a file only the name goes: its clusters belong to the store,
 * or to the leftover that is deleted after it.
 *
 * Any failure fails the commit. A delta that stays behind a store in use
 * would be merged over newer content at the next boot.
 */
static enum plfs_status old_files_delete(struct blkdev *card, FATFS *fs)
{
    static const char *const paths[] = {
        /* The older delta first: with only it left after a power cut, the
         * next boot would put older content over the merged image. */
        PLFS_OLD_DELTA_BAK_PATH, PLFS_OLD_DELTA_PATH, PLFS_OLD_DELTA_TMP_PATH,
        PLFS_OLD_BAK_PATH, PLFS_OLD_TMP_PATH,
    };
    const size_t count = sizeof(paths) / sizeof(paths[0]);
    DWORD start[sizeof(paths) / sizeof(paths[0]) + 1];
    bool found[sizeof(paths) / sizeof(paths[0])];

    /* Look at everything before the first change. */
    if (start_cluster(PERSISTENT_LFS_STORE_PATH, &start[count]) != PLFS_OK ||
        start[count] == 0) {
        return PLFS_CARD_ERROR;
    }
    for (size_t i = 0; i < count; i++) {
        enum plfs_status st = start_cluster(paths[i], &start[i]);
        if (st != PLFS_OK && st != PLFS_NOT_FOUND) {
            return PLFS_CARD_ERROR;
        }
        found[i] = st == PLFS_OK;
    }
    for (size_t i = 0; i < count; i++) {
        bool shared = false;
        if (!found[i]) {
            continue;
        }
        for (size_t j = i + 1; j <= count; j++) {
            shared = shared || (start[i] != 0 && start[i] == start[j]);
        }
        if (shared ? drop_name(card, fs, paths[i]) != PLFS_OK
                   : f_unlink(paths[i]) != FR_OK) {
            return PLFS_CARD_ERROR;
        }
    }
    return PLFS_OK;
}

/* ---- Open, create, commit ---- */

static size_t pages_for(size_t bytes)
{
    return (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
}

static struct blkdev *store_alloc(const char *name, struct blkdev *card,
                                  size_t image_bytes, uint32_t cluster_sectors)
{
    const uint32_t blocks = (uint32_t)(image_bytes / PLFS_BLOCK_SIZE);
    struct plfs_alloc *a = g_test_fail_alloc ? NULL : pmm_alloc_pages(pages_for(sizeof(*a)));
    if (!a) {
        return NULL;
    }
    memset(a, 0, sizeof(*a));

    struct plfs_priv *p = &a->priv;
    g_max_io = 0;
    const uint32_t cluster_bytes = cluster_sectors * PLFS_SECTOR;
    p->image_bytes = image_bytes;
    p->cluster_sectors = cluster_sectors;
    p->clusters = (uint32_t)((image_bytes + cluster_bytes - 1) / cluster_bytes);
    p->data_pages = pages_for(image_bytes);
    p->meta_pages = pages_for((size_t)blocks * 2u);
    p->map_pages = pages_for((size_t)p->clusters * sizeof(uint32_t));
    p->data = pmm_alloc_pages(p->data_pages);
    p->valid = pmm_alloc_pages(p->meta_pages);
    p->cluster_lba = pmm_alloc_pages(p->map_pages);
    pi_mutex_init(&p->lock);

    struct blkdev *dev = &a->dev;
    (void)uart_snprintf(dev->name, sizeof(dev->name), "%s", name);
    dev->read_size = 1;
    /* A metadata commit never shares a card sector with an earlier one, so
     * a power cut during a sector write cannot damage committed data. */
    dev->prog_size = PLFS_SECTOR;
    dev->block_size = PLFS_BLOCK_SIZE;
    dev->block_count = blocks;
    dev->ops = &plfs_ops;
    dev->priv = p;

    if (!p->data || !p->valid || !p->cluster_lba) {
        persistent_lfs_store_destroy(dev);
        return NULL;
    }
    memset(p->valid, 0, (size_t)blocks * 2u);
    p->dirty = p->valid + blocks;
    p->card = card;             /* from here on destroy releases it */
    return dev;
}

void persistent_lfs_store_destroy(struct blkdev *dev)
{
    if (!dev) {
        return;
    }
    struct plfs_priv *p = dev->priv;
    if (p->data) {
        pmm_free_pages(p->data, p->data_pages);
    }
    if (p->valid) {
        pmm_free_pages(p->valid, p->meta_pages);
    }
    if (p->cluster_lba) {
        pmm_free_pages(p->cluster_lba, p->map_pages);
    }
    if (p->card) {
        boot_media_release(p->card);
    }
    pmm_free_pages(dev, pages_for(sizeof(struct plfs_alloc)));
}

/* Build the device for an allocated file, whose volume is open. Takes over
 * the caller's reference to `card` when it succeeds. */
static enum plfs_status store_from_file(const char *name, struct blkdev *card,
                                        const FATFS *fs, const char *path,
                                        struct blkdev **dev_out)
{
    FIL fp;
    FRESULT res = f_open(&fp, path, FA_READ);
    if (res != FR_OK) {
        return from_fresult(res);
    }
    const FSIZE_t size = f_size(&fp);
    const DWORD start = fp.obj.sclust;
    (void)f_close(&fp);

    if (size == 0 || size % PLFS_BLOCK_SIZE != 0) {
        return PLFS_DAMAGED;
    }
    struct blkdev *dev = store_alloc(name, card, (size_t)size, fs->csize);
    if (!dev) {
        return PLFS_NO_MEMORY;
    }
    struct plfs_priv *p = dev->priv;
    enum plfs_status st = map_chain(p, fs, start);
    if (st != PLFS_OK) {
        p->card = NULL;
        persistent_lfs_store_destroy(dev);
        return st;
    }
    *dev_out = dev;
    return PLFS_OK;
}

enum plfs_status persistent_lfs_store_open(const char *name, struct blkdev **dev_out)
{
    FATFS fs;
    FILINFO fno;
    struct blkdev *dev = NULL;

    *dev_out = NULL;
    struct blkdev *card = boot_media_acquire();
    if (!card) {
        return PLFS_NO_MEDIA;
    }
    enum plfs_status st = volume_open(card, &fs);
    if (st != PLFS_OK) {
        boot_media_release(card);
        return st;
    }

    FRESULT res = f_stat(PERSISTENT_LFS_STORE_PATH, &fno);
    if (res == FR_NO_FILE) {
        res = f_stat(PLFS_OLD_BAK_PATH, &fno);
        if (res == FR_OK) {
            /* The old code was cut off between its two renames. */
            WARN("/mnt/files: taking files.lfs.bak as the store");
            res = f_rename(PLFS_OLD_BAK_PATH, PERSISTENT_LFS_STORE_PATH);
        }
    }
    st = from_fresult(res);
    if (st == PLFS_OK) {
        st = store_from_file(name, card, &fs, PERSISTENT_LFS_STORE_PATH, &dev);
    }
    if (st == PLFS_OK) {
        struct plfs_priv *p = dev->priv;
        enum plfs_status delta = old_delta_load(p, PLFS_OLD_DELTA_PATH);
        if (delta == PLFS_NOT_FOUND) {
            delta = old_delta_load(p, PLFS_OLD_DELTA_BAK_PATH);
        }
        p->old_delta = delta == PLFS_OK;

        /* A cut during the rename of files.lfs.bak leaves both names. */
        DWORD store_start, bak_start;
        enum plfs_status bak = start_cluster(PLFS_OLD_BAK_PATH, &bak_start);
        if (bak == PLFS_OK) {
            bak = start_cluster(PERSISTENT_LFS_STORE_PATH, &store_start);
            p->old_bak_name = bak == PLFS_OK && bak_start == store_start;
        } else if (bak == PLFS_NOT_FOUND) {
            bak = PLFS_OK;
        }
        if (bak == PLFS_OK && p->old_delta) {
            INFO("/mnt/files: merging the delta file of an older build");
        } else if (bak != PLFS_OK || delta != PLFS_NOT_FOUND) {
            p->card = NULL;     /* released below */
            persistent_lfs_store_destroy(dev);
            dev = NULL;
            st = PLFS_CARD_ERROR;
        }
    }
    volume_close();
    if (!dev) {
        boot_media_release(card);
    }
    *dev_out = dev;
    return st;
}

/* Allocate files.new at its full size. The size and the first cluster go to
 * the directory early, so that after a power cut the next create can free
 * what was allocated. */
static enum plfs_status allocate_new_file(void)
{
    FIL fp;
    FRESULT res = f_mkdir(PERSISTENT_LFS_STORE_DIR);
    if (res != FR_OK && res != FR_EXIST) {
        return from_fresult(res);
    }
    res = f_unlink(PERSISTENT_LFS_NEW_PATH);
    if (res != FR_OK && res != FR_NO_FILE) {
        return from_fresult(res);
    }
    res = f_open(&fp, PERSISTENT_LFS_NEW_PATH, FA_WRITE | FA_CREATE_NEW);
    if (res != FR_OK) {
        return from_fresult(res);
    }
    res = f_lseek(&fp, PLFS_SECTOR);
    if (res == FR_OK) {
        res = f_sync(&fp);
    }
    if (res == FR_OK) {
        res = f_lseek(&fp, g_create_bytes);
    }
    /* A full card does not fail the seek, it stops it short. */
    const bool full = res == FR_OK && f_tell(&fp) != g_create_bytes;
    FRESULT closed = f_close(&fp);
    if (full) {
        res = f_unlink(PERSISTENT_LFS_NEW_PATH);
        return res == FR_OK ? PLFS_NO_SPACE : from_fresult(res);
    }
    return from_fresult(res != FR_OK ? res : closed);
}

enum plfs_status persistent_lfs_store_create(const char *name, struct blkdev **dev_out)
{
    FATFS fs;
    struct blkdev *dev = NULL;

    *dev_out = NULL;
    struct blkdev *card = boot_media_acquire();
    if (!card) {
        return PLFS_NO_MEDIA;
    }
    enum plfs_status st = volume_open(card, &fs);
    if (st != PLFS_OK) {
        boot_media_release(card);
        return st;
    }
    st = allocate_new_file();
    if (st == PLFS_OK) {
        st = store_from_file(name, card, &fs, PERSISTENT_LFS_NEW_PATH, &dev);
        if (st == PLFS_DAMAGED || st == PLFS_NOT_FOUND) {
            st = PLFS_CARD_ERROR;   /* it was written a moment ago */
        }
        if (st == PLFS_NO_MEMORY) {
            (void)f_unlink(PERSISTENT_LFS_NEW_PATH);    /* give the space back */
        }
    }
    volume_close();
    if (st != PLFS_OK) {
        boot_media_release(card);
        return st;
    }
    /* The clusters hold whatever was there before. LittleFS does not care
     * what an unwritten block holds, so nothing is read or cleared. */
    struct plfs_priv *p = dev->priv;
    memset(p->data, 0xFF, p->image_bytes);
    memset(p->valid, PLFS_ALL_SECTORS, dev->block_count);
    p->created = true;
    *dev_out = dev;
    return PLFS_OK;
}

enum plfs_status persistent_lfs_store_commit(struct blkdev *dev)
{
    struct plfs_priv *p = dev->priv;
    enum plfs_status st = PLFS_OK;
    FATFS fs;

    if (p->committed) {
        return PLFS_OK;
    }
    fs_lock(&p->lock);
    if (p->created || p->old_delta) {
        st = flush(p) == BLKDEV_OK ? PLFS_OK : PLFS_CARD_ERROR;
    }
    p->sync_failed = false;     /* stays in RAM, so it blocks nothing */
    fs_unlock(&p->lock);

    if (st == PLFS_OK && (p->created || p->old_delta || p->old_bak_name)) {
        st = volume_open(p->card, &fs);
        if (st == PLFS_OK) {
            if (p->created) {
                st = rename_entry(p->card, &fs, PERSISTENT_LFS_NEW_PATH, "FILES   NEW",
                                  PERSISTENT_LFS_STORE_PATH, "FILES   LFS");
            } else if (p->old_delta) {
                st = old_files_delete(p->card, &fs);
            } else {
                st = drop_name(p->card, &fs, PLFS_OLD_BAK_PATH);
            }
            volume_close();
        }
    }
    if (st == PLFS_OK) {
        p->created = false;
        p->old_delta = false;
        p->old_bak_name = false;
        p->committed = true;
    }
    return st;
}

bool persistent_lfs_store_is_committed(struct blkdev *dev)
{
    return ((struct plfs_priv *)dev->priv)->committed;
}

uint32_t persistent_lfs_store_reads(struct blkdev *dev)
{
    return ((struct plfs_priv *)dev->priv)->reads;
}

uint32_t persistent_lfs_store_max_io_us(struct blkdev *dev)
{
    return dev->ops == &plfs_ops ?
        (uint32_t)(g_max_io * 1000000ULL / timer_get_frequency()) : 0;
}

uint32_t persistent_lfs_store_read_errors(struct blkdev *dev)
{
    return ((struct plfs_priv *)dev->priv)->read_errors;
}

enum plfs_status persistent_lfs_store_set_aside(char *name_out, size_t name_size)
{
    FATFS fs;
    struct blkdev *card = boot_media_acquire();
    if (!card) {
        return PLFS_NO_MEDIA;
    }
    enum plfs_status st = volume_open(card, &fs);
    if (st == PLFS_OK) {
        st = PLFS_BAD_LIMIT;
        for (int i = 1; i <= PERSISTENT_LFS_MAX_BAD && st == PLFS_BAD_LIMIT; i++) {
            char sfn[12];
            (void)uart_snprintf(name_out, name_size,
                                PERSISTENT_LFS_STORE_DIR "/files%d.bad", i);
            (void)uart_snprintf(sfn, sizeof(sfn), "FILES%d  BAD", i);
            st = rename_entry(card, &fs, PERSISTENT_LFS_STORE_PATH, "FILES   LFS",
                              name_out, sfn);
        }
        volume_close();
    }
    boot_media_release(card);
    return st;
}
