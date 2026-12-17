#ifndef FILES_MOUNT_H
#define FILES_MOUNT_H

#include <stdbool.h>
#include <stdint.h>

struct blkdev;
struct lfs_mount;

/*
 * /mnt/files: choose its backing, mount it and write the boot-managed files
 * (help, demo scripts, embedded models). Uses the store on the SD card
 * (persistent_lfs_store.h) when there is one, else a RAM disk, and says on
 * the console which one and why.
 *
 * Call after boot_media_allow_creates(): before that no SD card can be
 * opened and the store is never found (#1551).
 */
void files_init(void);

struct files_store {
    struct blkdev    *dev;
    struct lfs_mount *mnt;
    bool              created;  /* new and empty; call files_store_commit() */
    bool              on_card;  /* false: RAM disk */
};

/*
 * Mount the store on the SD card, creating it when the card has none. A
 * store whose content is damaged is renamed, reported and replaced by a new
 * one. A card error never counts as damage: the store is left alone and the
 * call fails.
 *
 * Returns false when there is no usable store and the caller has to use a
 * RAM disk; the reason is on the console.
 */
bool files_store_mount(const char *name, struct files_store *out);

/* Put a created store on the card, with what was written to it since
 * files_store_mount(). No effect on a store that was already there. */
void files_store_commit(struct files_store *fs);

void files_store_unmount(struct files_store *fs);

/* ---- Before a reset or power-off (#1561) ---- */

enum files_sync_status {
    FILES_SYNC_OK,          /* everything is on the SD card */
    FILES_SYNC_RAM,         /* no error, but /mnt/files is a RAM disk */
    FILES_SYNC_FAILED,      /* something is not saved */
};

/*
 * Write /mnt/files out, files still open for writing included, then wait
 * for the SD card to finish everything it was given. That covers the FAT
 * volume as well: its users close their files before they return, so FatFs
 * holds nothing back, but the card may still be programming.
 *
 * With `freeze`, /mnt/files takes no more changes after a sync that did not
 * fail, until files_thaw(). `*why` is set when the result is
 * FILES_SYNC_FAILED.
 *
 * A file operation of another task is waited for, at most 30 s; then the result
 * is FILES_SYNC_FAILED and nothing is frozen.
 */
enum files_sync_status files_sync(bool freeze, const char **why);
void files_thaw(void);

/* Unmount /mnt/files. Only for a system about to power off, after a files_sync()
 * with freeze. Gives up after 2 s when another task is still reading. */
void files_unmount(void);

/* files_sync() for one store; the tests call it directly. */
enum files_sync_status files_store_sync(struct files_store *fs, bool freeze,
                                        const char **why);

#if defined(ENABLE_BOOT_TESTS)
extern uint32_t files_sync_wait_ms_for_test;    /* 0: the real limit */
#endif

#endif /* FILES_MOUNT_H */
