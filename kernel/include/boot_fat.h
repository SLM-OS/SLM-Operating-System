/*
 * boot_fat.h - the one way to use FatFs volume "0:" (#802)
 *
 * FatFs has one volume here, one attached block device (diskio.c) and no lock
 * of its own (FF_FS_REENTRANT is 0). A session owns all three from begin to
 * end: it takes a sleeping lock, the card (boot_media.h), attaches the card to
 * FatFs and mounts the volume. A second task's begin waits until the first
 * one's session has ended, so nobody loses the volume in the middle of an
 * operation.
 *
 * The volume is FREE, or HELD by the task that began the session. All f_*
 * calls belong between begin and end, in the holder. `make check-boot-fat`
 * refuses an attach or a mount anywhere else in the kernel.
 *
 * The lock is an fs_lock (fs_lock.h), so its rules hold: task context,
 * interrupts on, no spinlock held, not from an lwIP callback. (On a CPU of a
 * cooperative build whose tasks all run with interrupts off, that is a task's
 * normal state and it can sleep in it: task_entry_unmasks_irq().) The boot code
 * in kernel_main() is not a task and takes no lock, but is tracked as a holder.
 * task_kill() refuses a holder, and takes a waiter out of the queue.
 *
 * Lock order: shell mutation lock, session, then the file system locks
 * (LittleFS mount, /mnt/files store). A holder may read and write /mnt/files;
 * code that holds one of those locks must not begin a session.
 */
#ifndef BOOT_FAT_H
#define BOOT_FAT_H

#include <stdbool.h>
#include "../lib/fatfs/ff.h"

struct blkdev;

enum boot_fat_status {
    BOOT_FAT_OK = 0,
    BOOT_FAT_NO_MEDIA,      /* no card, or too early in the boot for one */
    BOOT_FAT_NO_VOLUME,     /* a card without a FAT volume FatFs can use */
    BOOT_FAT_CARD_ERROR,    /* the card failed while mounting */
    BOOT_FAT_NESTED,        /* the caller already holds the volume (a bug) */
};

enum boot_fat_mode {
    BOOT_FAT_NORMAL,
    /* Every write is on the card before the next one starts. FatFs orders its
     * writes so that a power cut between two of them does little harm, but it
     * syncs only at the end of an operation, and a card may finish buffered
     * writes in another order. */
    BOOT_FAT_ORDERED,
};

/* Valid until the session ends. */
struct boot_fat_volume {
    FATFS         *fs;
    struct blkdev *card;    /* the card itself, also in BOOT_FAT_ORDERED mode */
};

/* Wait for the volume, then attach and mount it. On anything but BOOT_FAT_OK
 * nothing is held and boot_fat_session_end() must not be called. */
enum boot_fat_status boot_fat_session_begin(enum boot_fat_mode mode,
                                            struct boot_fat_volume *vol);

/* Unmount, detach and let the next task in. Files must be closed before.
 * Changes nothing and returns false, with an [ERROR] line, when the caller
 * does not hold the volume. */
bool boot_fat_session_end(void);

/* Whether the caller holds the volume. */
bool boot_fat_session_held(void);

#endif /* BOOT_FAT_H */
