/*
 * fat_entry.h - replace a file's contents with one block write (#1552).
 *
 * FatFs cannot rename over an existing file, so "delete, then rename"
 * has a moment with no file. A FAT directory entry keeps a file's first
 * cluster and size in one 32-byte slot of one 512-byte sector, so
 * rewriting that sector switches the name from the old contents to the
 * new ones in a single block write.
 *
 * The caller must hold the volume to itself (FatFs is not reentrant)
 * and must have no file or directory open on it: fat_entry_repoint()
 * mounts the volume again, which makes every open object invalid.
 */

#ifndef FAT_ENTRY_H
#define FAT_ENTRY_H

#include "../lib/fatfs/ff.h"

/* First cluster (0 for an empty file) and size of `path`. */
FRESULT fat_entry_get(const char *path, DWORD *cluster, DWORD *size);

/*
 * Make `path` name the cluster chain at `cluster`, `size` bytes long. The
 * chain it named before is neither freed nor changed.
 *
 * Order: everything written so far is settled on the card, the directory
 * sector is read from the card, written once and settled, read back and
 * compared. Then `fs` is mounted again, so FatFs holds no copy of the
 * sector from before the change. `vol` is the mount path ("0:").
 *
 * After an error the entry holds either the old or the new value.
 */
FRESULT fat_entry_repoint(FATFS *fs, const char *vol, const char *path,
                          DWORD cluster, DWORD size);

/*
 * Check that the chain at `cluster` has exactly the number of clusters a
 * `size`-byte file needs and is terminated, and that both copies of the
 * FAT agree on it. FatFs does not report a failed write to the second
 * copy. FAT32 only; FR_INT_ERR when the chain is bad.
 */
FRESULT fat_chain_check(FATFS *fs, DWORD cluster, DWORD size);

#endif /* FAT_ENTRY_H */
