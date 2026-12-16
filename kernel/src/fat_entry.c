/*
 * fat_entry.c - replace a file's contents with one block write (#1552).
 * See kernel/include/fat_entry.h.
 */

#include "fat_entry.h"

#include <stdint.h>
#include <string.h>

#include "../lib/fatfs/diskio.h"

/* Directory entry fields (FAT specification). */
#define DIRENT_CLUSTER_HI   20u
#define DIRENT_CLUSTER_LO   26u
#define DIRENT_SIZE         28u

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

FRESULT fat_chain_check(FATFS *fs, DWORD cluster, DWORD size)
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
