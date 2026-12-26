#ifndef PERSISTENT_LFS_STORE_H
#define PERSISTENT_LFS_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct blkdev;

/*
 * Persistent LittleFS store (#1551): a block device whose content is one
 * file, 0:/slmstore/files.lfs, on the FAT boot partition.
 *
 * The file is created once at its full size. After that the store writes
 * changed sectors straight to the file's own clusters and never opens the
 * FAT volume, so the file allocation table and the directories, which the
 * firmware needs to find the kernel, are not written again. LittleFS on top
 * of it is built for writes that a power cut can stop anywhere, as long as
 * everything before a sync is on the card before anything after it; the
 * sync operation here keeps that promise down to the card.
 *
 * Sectors are read from the card on first use and kept in RAM. Card I/O runs
 * under a sleeping lock (fs_lock.h), with interrupts on. One write command has at
 * most 128 sectors (64 KB); the card driver turns interrupts off only for short
 * steps of it, at most the copy of one 512-byte block (sdhci.c).
 *
 * Open, create, commit and set_aside each run in a session on the FAT volume
 * (boot_fat.h, #802) and follow its rules: a caller that already has a session
 * gets PLFS_CARD_ERROR. The block device operations do not use FatFs.
 */

#define PERSISTENT_LFS_STORE_DIR   "0:/slmstore"
#define PERSISTENT_LFS_STORE_PATH  "0:/slmstore/files.lfs"
/* Size of a new store. LittleFS's lookahead buffer covers all its blocks, so
 * the search for free blocks reads the card only once per boot. */
#define PERSISTENT_LFS_STORE_BYTES (32u * 1024u * 1024u)
/* A store under creation. It holds no user data until it is renamed. */
#define PERSISTENT_LFS_NEW_PATH    "0:/slmstore/files.new"
/* Damaged stores set aside: files1.bad to files4.bad. */
#define PERSISTENT_LFS_MAX_BAD     4

enum plfs_status {
    PLFS_OK = 0,
    PLFS_NO_MEDIA,    /* no SD card or no FAT volume on it */
    PLFS_NOT_FOUND,   /* the card has no files.lfs */
    PLFS_CARD_ERROR,  /* the card failed a read or a write; change nothing */
    PLFS_DAMAGED,     /* files.lfs exists but its size or chain is wrong */
    PLFS_NO_SPACE,    /* the card cannot hold a new store */
    PLFS_NO_MEMORY,
    PLFS_BAD_LIMIT,   /* PERSISTENT_LFS_MAX_BAD stores are already set aside */
};

const char *persistent_lfs_status_str(enum plfs_status st);

/*
 * Open the existing store. Writes stay in RAM until
 * persistent_lfs_store_commit(): the caller mounts LittleFS first, and only
 * a store that mounts is written to. Also picks up the delta file that
 * builds of April 2026 kept beside the image; the commit writes it into the
 * image and deletes it.
 */
enum plfs_status persistent_lfs_store_open(const char *name,
                                           struct blkdev **dev_out);

/*
 * Create a new, unformatted store as files.new. Nothing but the space
 * allocation reaches the card before persistent_lfs_store_commit(), which
 * writes the content and then gives the file its real name in one sector
 * write. A power cut before that leaves at most a files.new, which the next
 * create deletes.
 */
enum plfs_status persistent_lfs_store_create(const char *name,
                                             struct blkdev **dev_out);

/*
 * End the RAM-only phase of either call above. On failure the device stays
 * RAM-only: it works, and nothing more is written to the card.
 */
enum plfs_status persistent_lfs_store_commit(struct blkdev *dev);

/* True once the store is committed: a successful sync is on the card. */
bool persistent_lfs_store_is_committed(struct blkdev *dev);

/* Reads that failed on the card, retries included. Tells a LittleFS mount
 * that failed on content from one that failed on the card. */
uint32_t persistent_lfs_store_read_errors(struct blkdev *dev);

/* Reads from the card for block data so far, one per command. */
uint32_t persistent_lfs_store_reads(struct blkdev *dev);

/* Longest single read or write command since the store was opened, with the
 * time other tasks ran meanwhile. Interrupts are on during most of it; the time
 * they are off is in sdhci_get_stats(). 0 for any other block device. */
uint32_t persistent_lfs_store_max_io_us(struct blkdev *dev);

/*
 * Rename a damaged files.lfs to the first free filesN.bad, in one sector
 * write. Never overwrites one and never deletes one: when all are taken it
 * returns PLFS_BAD_LIMIT and changes nothing.
 */
enum plfs_status persistent_lfs_store_set_aside(char *name_out,
                                                size_t name_size);

void persistent_lfs_store_destroy(struct blkdev *dev);

/* Test-only: size of a newly created store; 0 restores the default. */
void persistent_lfs_store_test_set_size(size_t bytes);
/* Test-only: the store's own memory allocation fails. */
void persistent_lfs_store_test_fail_alloc(bool fail);

#endif /* PERSISTENT_LFS_STORE_H */
