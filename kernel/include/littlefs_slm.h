/*
 * littlefs_slm.h - LittleFS Wrapper for SLM-OS
 *
 * Provides a simplified interface to LittleFS, bridging it to the
 * block device abstraction layer.
 */

#ifndef LITTLEFS_SLM_H
#define LITTLEFS_SLM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "blkdev.h"

/*
 * Include LittleFS header for type definitions and constants.
 * This provides:
 *   - lfs_t, lfs_file_t, lfs_dir_t types
 *   - LFS_ERR_* error codes
 *   - LFS_O_* open flags
 *   - LFS_TYPE_* file types
 *   - LFS_SEEK_* seek modes
 */
#include "lfs.h"

/* LittleFS configuration for SLM-OS */
/* LFS file cache size. Bumped from 256 to 4096 (= ramdisk
 * block_size) for #597 throughput. With cache_size=256 and
 * block_size=4096, each 4 KB data block required 16 cache flushes
 * during a bulk write, capping `xput-bin` throughput at ~320 KB/s
 * on a fresh file. With cache_size=4096, one flush per block. The
 * cache is per-open-file, so the BSS cost is
 * cache_size × LFS_SLM_MAX_FILES (4) = 16 KB extra per mount —
 * trivial on Pi 5/Jetson with GBs of RAM. The metadata lookahead
 * cache + read/program buffers are sized via the same constant
 * (see g_lfs_state in littlefs_slm.c) and benefit equally. */
#define LFS_SLM_CACHE_SIZE      4096   /* Read/program cache size */
/* Lookahead buffer size in BYTES; each byte tracks 8 blocks. With
 * the default 32 MB ramdisk (8192 blocks), the prior 16-byte
 * lookahead (= 128 blocks) was exhausted ~64 times per full upload,
 * each exhaustion triggering a full-disk metadata scan. Bumped to
 * 1024 bytes (= 8192 blocks = whole 32 MB ramdisk) so a single scan
 * covers all blocks for any sane workload. Cost: 1 KB BSS per
 * mount. */
#define LFS_SLM_LOOKAHEAD_SIZE  1024   /* Lookahead buffer size (in bytes, tracks 8192 blocks) */
#define LFS_SLM_BLOCK_CYCLES    500    /* Wear leveling cycles before moving metadata */

/* Maximum open files/directories */
#define LFS_SLM_MAX_FILES       4
#define LFS_SLM_MAX_DIRS        4

/*
 * File/directory info structure (simplified from lfs_info).
 * Uses the same name field size as LFS_NAME_MAX.
 */
struct lfs_entry_info {
    uint8_t type;               /* LFS_TYPE_REG or LFS_TYPE_DIR */
    uint32_t size;              /* File size (only valid for files) */
    char name[LFS_NAME_MAX+1];  /* Null-terminated name */
};

/*
 * LittleFS mount context.
 * Contains all state needed for a mounted filesystem.
 */
struct lfs_mount;  /* Opaque type, defined in implementation */

/*
 * Initialize the LittleFS subsystem.
 * Must be called before any other littlefs_* functions.
 */
void littlefs_init(void);

/*
 * Mount a LittleFS filesystem on a block device.
 *
 * @dev:     Block device to mount
 * @format:  If true, format the device before mounting
 *
 * Returns: Mount context on success, NULL on failure
 */
struct lfs_mount *littlefs_mount(struct blkdev *dev, bool format);

/*
 * As littlefs_mount(), and stores the reason for a failure in *err_out:
 * LFS_ERR_CORRUPT or LFS_ERR_INVAL when the device does not hold a usable
 * filesystem, LFS_ERR_IO when it could not be read, LFS_ERR_NOMEM when
 * there is no free mount slot.
 */
struct lfs_mount *littlefs_mount_err(struct blkdev *dev, bool format,
                                     int *err_out);

/* The block device a mount is on (NULL for a NULL mount). */
struct blkdev *littlefs_mount_device(const struct lfs_mount *mnt);

/*
 * Unmount a LittleFS filesystem.
 *
 * @mnt: Mount context from littlefs_mount()
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_unmount(struct lfs_mount *mnt);

/* The same, but LITTLEFS_ERR_BUSY, and still mounted, when another task's
 * operation does not end within wait_ms. */
int littlefs_unmount_timeout(struct lfs_mount *mnt, uint32_t wait_ms);

/*
 * Format a block device with LittleFS.
 * Device does not need to be mounted.
 *
 * @dev: Block device to format
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_format(struct blkdev *dev);

/*
 * Get filesystem statistics.
 *
 * @mnt:          Mount context
 * @total_blocks: Output: total blocks in filesystem
 * @used_blocks:  Output: blocks currently in use
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_stat(struct lfs_mount *mnt,
                  uint32_t *total_blocks,
                  uint32_t *used_blocks);

/*
 * Write everything out: sync each file that is open for writing, then the
 * block device. Every file is tried; the first error is returned.
 *
 * Any failed write, sync, truncate, seek, read or close of a file open for
 * writing since the last call is reported too, once, also when the file is
 * closed by now or the cause was a full disk: its content may be incomplete,
 * lfs_file_close() returns 0 for it, and not every caller looks at the result
 * (#1608). A file that is still open and failed is reported every time.
 *
 * Not reported: a failed open, mkdir, remove or rename, which changed no file
 * content and returned its own error. Sectors that such a call left unwritten
 * are written here, and are an error if that fails.
 *
 * With `freeze`, a sync without errors also stops all further changes: until
 * littlefs_thaw(), opening for writing, writing, mkdir, remove and rename
 * return LITTLEFS_ERR_FROZEN. Nothing can get between the sync and the
 * freeze. After an error the file system is not frozen.
 *
 * Another task's operation is waited for, but at most wait_ms: then the call
 * returns LITTLEFS_ERR_BUSY, with nothing written or frozen.
 * littlefs_thaw() waits for nothing.
 */
#define LITTLEFS_ERR_FROZEN  (-30)
#define LITTLEFS_ERR_BUSY    (-31)
int littlefs_sync(struct lfs_mount *mnt, bool freeze, uint32_t wait_ms);
void littlefs_thaw(struct lfs_mount *mnt);

#if defined(ENABLE_BOOT_TESTS)
/* Take or release the mount's lock, as an operation that hangs would hold it. */
void littlefs_hold_for_test(struct lfs_mount *mnt, bool hold);
/* Set the generation of every file and directory slot. None may be open. */
void littlefs_set_generation_for_test(struct lfs_mount *mnt, uint32_t generation);
#endif

/* ---- File Operations ---- */

/*
 * Make the file at `path` hold exactly `size` bytes of `data`. A file that
 * already does is only read, so boot-managed files on the SD card cost no
 * writes when nothing changed (#1551).
 *
 * Returns: 0 when the file holds the data, negative error code on failure
 */
int littlefs_put_file(struct lfs_mount *mnt, const char *path,
                      const void *data, size_t size);

/*
 * Open a file.
 *
 * @mnt:   Mount context
 * @path:  Path to file (relative to mount root)
 * @flags: Open flags (LFS_O_* values)
 *
 * Returns: File handle (>= 0) on success, negative error code on failure
 */
int littlefs_file_open(struct lfs_mount *mnt, const char *path, int flags);

/*
 * As littlefs_file_open(), and stores the handle in `*record` before the
 * calling task can be killed: whoever cleans up after the task finds every
 * handle it got (#1802). `*record` is not changed on failure.
 */
int littlefs_file_open_recorded(struct lfs_mount *mnt, const char *path, int flags,
                                int *record);

/*
 * Close a file.
 *
 * @mnt:    Mount context
 * @handle: File handle from littlefs_file_open()
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_file_close(struct lfs_mount *mnt, int handle);

/*
 * Read from a file.
 *
 * @mnt:    Mount context
 * @handle: File handle
 * @buffer: Destination buffer
 * @size:   Maximum bytes to read
 *
 * Returns: Number of bytes read (>= 0), or negative error code
 */
int littlefs_file_read(struct lfs_mount *mnt, int handle,
                       void *buffer, size_t size);

/*
 * Write to a file.
 *
 * @mnt:    Mount context
 * @handle: File handle
 * @buffer: Source buffer
 * @size:   Number of bytes to write
 *
 * Returns: Number of bytes written (>= 0), or negative error code
 */
int littlefs_file_write(struct lfs_mount *mnt, int handle,
                        const void *buffer, size_t size);

/*
 * Seek within a file.
 *
 * @mnt:    Mount context
 * @handle: File handle
 * @offset: Seek offset
 * @whence: LFS_SEEK_SET, LFS_SEEK_CUR, or LFS_SEEK_END
 *
 * Returns: New file position (>= 0), or negative error code
 */
int littlefs_file_seek(struct lfs_mount *mnt, int handle,
                       int32_t offset, int whence);

/*
 * Get file size.
 *
 * @mnt:    Mount context
 * @handle: File handle
 *
 * Returns: File size (>= 0), or negative error code
 */
int littlefs_file_size(struct lfs_mount *mnt, int handle);

/*
 * Sync file to storage.
 *
 * @mnt:    Mount context
 * @handle: File handle
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_file_sync(struct lfs_mount *mnt, int handle);

/*
 * Truncate file to specified size.
 *
 * @mnt:    Mount context
 * @handle: File handle
 * @size:   New file size
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_file_truncate(struct lfs_mount *mnt, int handle, uint32_t size);

/* ---- Directory Operations ---- */

/*
 * Open a directory for reading.
 *
 * @mnt:  Mount context
 * @path: Path to directory (relative to mount root, use "" for root)
 *
 * Returns: Directory handle (>= 0) on success, negative error code on failure
 */
int littlefs_dir_open(struct lfs_mount *mnt, const char *path);

/*
 * Close a directory.
 *
 * @mnt:    Mount context
 * @handle: Directory handle
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_dir_close(struct lfs_mount *mnt, int handle);

/*
 * Read the next entry from a directory.
 *
 * @mnt:    Mount context
 * @handle: Directory handle
 * @info:   Output: entry information
 *
 * Returns: 1 if entry read, 0 if end of directory, negative error code on failure
 */
int littlefs_dir_read(struct lfs_mount *mnt, int handle,
                      struct lfs_entry_info *info);

/*
 * Create a directory.
 *
 * @mnt:  Mount context
 * @path: Path for new directory
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_mkdir(struct lfs_mount *mnt, const char *path);

/*
 * Remove a file or empty directory.
 *
 * @mnt:  Mount context
 * @path: Path to remove
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_remove(struct lfs_mount *mnt, const char *path);

/*
 * Get information about a file or directory.
 *
 * @mnt:  Mount context
 * @path: Path to query
 * @info: Output: entry information
 *
 * Returns: LFS_OK on success, negative error code on failure
 */
int littlefs_stat_path(struct lfs_mount *mnt, const char *path,
                       struct lfs_entry_info *info);

/*
 * Rename a file or directory.
 *
 * @mnt:     Mount context
 * @oldpath: Current path
 * @newpath: New path
 *
 * Returns: LFS_OK on success, negative error code on failure;
 * LFS_ERR_INVAL, with nothing changed, for a directory into itself.
 */
int littlefs_rename(struct lfs_mount *mnt,
                    const char *oldpath, const char *newpath);

/* ---- Utility Functions ---- */

/*
 * Get the underlying LittleFS handle (for advanced use).
 */
lfs_t *littlefs_get_lfs(struct lfs_mount *mnt);

/*
 * Get the block device for a mount.
 */
struct blkdev *littlefs_get_blkdev(struct lfs_mount *mnt);

/*
 * Longest single operation on this mount since the mount, in microseconds:
 * how long another user of the files may have to wait. Interrupts are on
 * during it, except for the short steps of the card driver (sdhci.c).
 */
uint32_t littlefs_max_op_us(struct lfs_mount *mnt);

#endif /* LITTLEFS_SLM_H */
