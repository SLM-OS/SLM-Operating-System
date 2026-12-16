/*
 * fat_entry.c - replace a file's contents with one block write (#1552).
 * See kernel/include/fat_entry.h.
 */

#include "fat_entry.h"

#include <stdint.h>
#include <string.h>

#include "pmm.h"
#include "../lib/fatfs/diskio.h"

/* Directory entry fields (FAT specification). */
#define DIRENT_ATTR         11u
#define DIRENT_CLUSTER_HI   20u
#define DIRENT_CLUSTER_LO   26u
#define DIRENT_SIZE         28u
#define DIRENT_BYTES        32u
#define DIRENT_END          0x00u
#define DIRENT_DELETED      0xE5u
#define ATTR_VOLUME_ID      0x08u       /* set in labels and in long-name entries */
#define ATTR_DIRECTORY      0x10u

#define FAT32_ENTRY_MASK    0x0FFFFFFFu
#define FAT32_EOC_MIN       0x0FFFFFF8u
#define FAT32_PER_SECTOR    (FF_MAX_SS / 4u)

/* FatFs is single-threaded, and so is this file: one set of buffers. */
static FIL g_fil;
static BYTE g_sector[FF_MAX_SS];
static BYTE g_sector2[FF_MAX_SS];

static DWORD get_le16(const BYTE *p)
{
    return (DWORD)p[0] | ((DWORD)p[1] << 8);
}

static DWORD get_le32(const BYTE *p)
{
    return get_le16(p) | (get_le16(p + 2) << 16);
}

static void put_le16(BYTE *p, DWORD v)
{
    p[0] = (BYTE)v;
    p[1] = (BYTE)(v >> 8);
}

FRESULT fat_entry_get(const char *path, DWORD *cluster, DWORD *size)
{
    FRESULT res = f_open(&g_fil, path, FA_READ);
    if (res != FR_OK) {
        return res;
    }
    *cluster = g_fil.obj.sclust;
    *size = (DWORD)g_fil.obj.objsize;
    return f_close(&g_fil);
}

/* One read-modify-write of the sector holding the open file's entry. */
static FRESULT repoint_sector(FATFS *fs, LBA_t sector, UINT offset,
                              DWORD old_cluster, DWORD cluster, DWORD size)
{
    /* The new contents and their FAT chain must be on the card first. */
    if (disk_ioctl(fs->pdrv, CTRL_SYNC, NULL) != RES_OK ||
        disk_read(fs->pdrv, g_sector, sector, 1) != RES_OK) {
        return FR_DISK_ERR;
    }

    BYTE *entry = g_sector + offset;
    if (((get_le16(entry + DIRENT_CLUSTER_HI) << 16) |
         get_le16(entry + DIRENT_CLUSTER_LO)) != old_cluster) {
        return FR_INT_ERR;      /* not the entry FatFs opened */
    }
    put_le16(entry + DIRENT_CLUSTER_HI, cluster >> 16);
    put_le16(entry + DIRENT_CLUSTER_LO, cluster);
    put_le16(entry + DIRENT_SIZE, size);
    put_le16(entry + DIRENT_SIZE + 2, size >> 16);

    if (disk_write(fs->pdrv, g_sector, sector, 1) != RES_OK ||
        disk_ioctl(fs->pdrv, CTRL_SYNC, NULL) != RES_OK ||
        disk_read(fs->pdrv, g_sector2, sector, 1) != RES_OK) {
        return FR_DISK_ERR;
    }
    return memcmp(g_sector, g_sector2, sizeof(g_sector)) == 0 ? FR_OK
                                                              : FR_DISK_ERR;
}

FRESULT fat_entry_repoint(FATFS *fs, const char *vol, const char *path,
                          DWORD cluster, DWORD size)
{
    FRESULT res = f_open(&g_fil, path, FA_READ);
    if (res != FR_OK) {
        return res;
    }
    LBA_t sector = g_fil.dir_sect;
    UINT offset = (UINT)(g_fil.dir_ptr - fs->win);
    DWORD old_cluster = g_fil.obj.sclust;
    res = f_close(&g_fil);
    if (res != FR_OK) {
        return res;
    }
    /* A dirty window would be written over the new entry later. Every
     * FatFs call that modifies the volume flushes it before returning. */
    if (fs->wflag != 0) {
        return FR_INT_ERR;
    }

    res = repoint_sector(fs, sector, offset, old_cluster, cluster, size);

    /* Drop FatFs's copy of the sector, whatever happened to the write. */
    FRESULT mount_res = f_mount(fs, vol, 1);
    return res != FR_OK ? res : mount_res;
}

static bool bit_get(const uint64_t *map, DWORD n)
{
    return (map[n / 64u] >> (n % 64u)) & 1u;
}

static void bit_set(uint64_t *map, DWORD n)
{
    map[n / 64u] |= 1ull << (n % 64u);
}

/* fat_chain_check(); also marks the chain's clusters in `map` unless NULL. */
static FRESULT chain_walk(FATFS *fs, DWORD cluster, DWORD size, uint64_t *map)
{
    if (fs->fs_type != FS_FAT32) {
        return FR_NO_FILESYSTEM;
    }
    DWORD cluster_bytes = (DWORD)fs->csize * FF_MAX_SS;
    DWORD left = size / cluster_bytes + (size % cluster_bytes != 0);
    if (left == 0) {
        return cluster == 0 ? FR_OK : FR_INT_ERR;
    }

    LBA_t loaded = 0;           /* sector 0 is the MBR, never a FAT sector */
    while (left-- > 0) {
        if (cluster < 2 || cluster >= fs->n_fatent) {
            return FR_INT_ERR;
        }
        if (map) {
            bit_set(map, cluster);
        }
        LBA_t sector = fs->fatbase + cluster / FAT32_PER_SECTOR;
        if (sector != loaded) {
            if (disk_read(fs->pdrv, g_sector, sector, 1) != RES_OK) {
                return FR_DISK_ERR;
            }
            if (fs->n_fats == 2 &&
                disk_read(fs->pdrv, g_sector2, sector + fs->fsize, 1) != RES_OK) {
                return FR_DISK_ERR;
            }
            loaded = sector;
        }
        UINT at = (UINT)(cluster % FAT32_PER_SECTOR) * 4u;
        DWORD next = get_le32(g_sector + at) & FAT32_ENTRY_MASK;
        if (fs->n_fats == 2 &&
            (get_le32(g_sector2 + at) & FAT32_ENTRY_MASK) != next) {
            return FR_INT_ERR;
        }
        cluster = next;
    }
    return cluster >= FAT32_EOC_MIN ? FR_OK : FR_INT_ERR;
}

FRESULT fat_chain_check(FATFS *fs, DWORD cluster, DWORD size)
{
    return chain_walk(fs, cluster, size, NULL);
}

/* Working memory of one fat_chain_exclusive() call: a bit per cluster. */
struct owner_scan {
    uint64_t *chain;            /* clusters of the chain in question */
    uint64_t *todo;             /* first clusters of directories to read */
    uint64_t *seen;             /* the same, already queued once */
    DWORD words;                /* length of each map */
    BYTE *io;                   /* one page */
    unsigned starts;            /* directory entries that start in `chain` */
};

#define IO_SECTORS          (PAGE_SIZE / FF_MAX_SS)

/* Does a cluster outside the chain link into it? */
static FRESULT scan_fat(FATFS *fs, const struct owner_scan *s, bool *linked)
{
    const DWORD per_io = IO_SECTORS * FAT32_PER_SECTOR;

    *linked = false;
    for (DWORD base = 0; base < fs->n_fatent; base += per_io) {
        LBA_t first = base / FAT32_PER_SECTOR;
        UINT count = fs->fsize - first < IO_SECTORS ? (UINT)(fs->fsize - first)
                                                    : IO_SECTORS;
        if (disk_read(fs->pdrv, s->io, fs->fatbase + first, count) != RES_OK) {
            return FR_DISK_ERR;
        }
        for (DWORD i = 0; i < count * FAT32_PER_SECTOR; i++) {
            DWORD from = base + i;
            DWORD to = get_le32(s->io + i * 4u) & FAT32_ENTRY_MASK;
            if (to < 2 || to >= fs->n_fatent || !bit_get(s->chain, to)) {
                continue;
            }
            if (from >= 2 && from < fs->n_fatent && !bit_get(s->chain, from)) {
                *linked = true;
                return FR_OK;
            }
        }
    }
    return FR_OK;
}

/* Account for the entries of one directory sector. Returns false at the
 * end-of-directory mark. `*bad` is set on an entry that makes no sense. */
static bool scan_dir_sector(FATFS *fs, struct owner_scan *s, const BYTE *sector,
                            bool *bad)
{
    for (UINT at = 0; at < FF_MAX_SS; at += DIRENT_BYTES) {
        const BYTE *e = sector + at;
        if (e[0] == DIRENT_END) {
            return false;
        }
        if (e[0] == DIRENT_DELETED || e[0] == '.' ||
            (e[DIRENT_ATTR] & ATTR_VOLUME_ID)) {
            continue;           /* '.': only "." and ".." start with a dot */
        }
        DWORD start = ((get_le16(e + DIRENT_CLUSTER_HI) << 16) |
                       get_le16(e + DIRENT_CLUSTER_LO)) & FAT32_ENTRY_MASK;
        bool in_range = start >= 2 && start < fs->n_fatent;
        if (in_range && bit_get(s->chain, start)) {
            s->starts++;
        }
        if (e[DIRENT_ATTR] & ATTR_DIRECTORY) {
            if (!in_range) {
                *bad = true;
            } else if (!bit_get(s->seen, start)) {
                bit_set(s->seen, start);
                bit_set(s->todo, start);
            }
        }
    }
    return true;
}

/* Read the directory at `cluster`, along its chain. */
static FRESULT scan_dir(FATFS *fs, struct owner_scan *s, DWORD cluster, bool *bad)
{
    for (DWORD steps = 0; steps < fs->n_fatent; steps++) {
        if (cluster < 2 || cluster >= fs->n_fatent) {
            *bad = true;
            return FR_OK;
        }
        LBA_t sector = fs->database + (LBA_t)(cluster - 2u) * fs->csize;
        for (UINT i = 0; i < fs->csize; i++) {
            if (disk_read(fs->pdrv, s->io, sector + i, 1) != RES_OK) {
                return FR_DISK_ERR;
            }
            if (!scan_dir_sector(fs, s, s->io, bad)) {
                return FR_OK;
            }
        }
        if (disk_read(fs->pdrv, s->io, fs->fatbase + cluster / FAT32_PER_SECTOR,
                      1) != RES_OK) {
            return FR_DISK_ERR;
        }
        cluster = get_le32(s->io + (cluster % FAT32_PER_SECTOR) * 4u) &
                  FAT32_ENTRY_MASK;
        if (cluster >= FAT32_EOC_MIN) {
            return FR_OK;
        }
    }
    *bad = true;                /* the chain is a loop */
    return FR_OK;
}

/* Read every directory. Each is queued once, so this ends. */
static FRESULT scan_dirs(FATFS *fs, struct owner_scan *s, bool *bad)
{
    DWORD root = (DWORD)fs->dirbase;    /* FAT32: a cluster number */
    if (root < 2 || root >= fs->n_fatent || bit_get(s->chain, root)) {
        *bad = true;
        return FR_OK;
    }
    bit_set(s->seen, root);
    bit_set(s->todo, root);
    for (bool found = true; found; ) {
        found = false;
        for (DWORD w = 0; w < s->words; w++) {
            while (s->todo[w] != 0) {
                DWORD b = (DWORD)__builtin_ctzll(s->todo[w]);
                s->todo[w] &= s->todo[w] - 1u;
                found = true;
                FRESULT res = scan_dir(fs, s, w * 64u + b, bad);
                if (res != FR_OK || *bad) {
                    return res;
                }
            }
        }
    }
    return FR_OK;
}

FRESULT fat_chain_exclusive(FATFS *fs, DWORD cluster, DWORD size,
                            bool *exclusive)
{
    *exclusive = false;
    if (fs->fs_type != FS_FAT32 || cluster == 0 || fs->wflag != 0) {
        return FR_OK;
    }

    struct owner_scan s = { .words = fs->n_fatent / 64u + 1u };
    size_t bytes = 3u * (size_t)s.words * sizeof(uint64_t);
    size_t pages = 1u + (bytes + PAGE_SIZE - 1u) / PAGE_SIZE;
    BYTE *mem = pmm_alloc_pages(pages);
    if (!mem) {
        return FR_OK;
    }
    memset(mem, 0, pages * PAGE_SIZE);
    s.io = mem;
    s.chain = (uint64_t *)(void *)(mem + PAGE_SIZE);
    s.todo = s.chain + s.words;
    s.seen = s.todo + s.words;

    bool linked = true, bad = false;
    FRESULT res = chain_walk(fs, cluster, size, s.chain);
    if (res == FR_OK) {
        res = scan_fat(fs, &s, &linked);
        if (res == FR_OK && !linked) {
            res = scan_dirs(fs, &s, &bad);
        }
        *exclusive = res == FR_OK && !linked && !bad && s.starts == 1;
    } else if (res != FR_DISK_ERR) {
        res = FR_OK;            /* a bad chain: not proven */
    }
    pmm_free_pages(mem, pages);
    return res;
}
