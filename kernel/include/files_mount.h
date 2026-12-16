#ifndef FILES_MOUNT_H
#define FILES_MOUNT_H

#include <stdbool.h>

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

#endif /* FILES_MOUNT_H */
