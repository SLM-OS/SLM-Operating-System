/*
 * boot_ssh.h - SSH host key and user file handed over by the UEFI stub (#1400).
 *
 * A UEFI-direct boot (Jetson, QEMU's UEFI firmware) has no storage driver
 * at run time (ADR 0002), so /mnt/files is a RAM disk there and nothing
 * written to it survives a reboot. For sshd that meant a new host key and
 * an empty user list on every boot. The stub therefore reads two small
 * files from the boot partition (the ESP) while the firmware's file
 * protocols are alive (efi_ssh_load(), kernel/arch/arm64/efi_ssh.c):
 *
 *   \slmos\ssh\host_ed25519_key    the host key
 *   \slmos\ssh\passwd              the user file
 *
 * and leaves their bytes, with the outcome of each read, in the record
 * below. scripts/slmos-ssh-state.py makes the files and
 * scripts/jetson-uefi-deploy.sh --ssh-state writes them to the ESP.
 *
 * Each file is an envelope around the payload the kernel already used on
 * /mnt/files (the 64-byte seed||public key, the passwd text):
 *
 *   offset  size  field
 *        0     8  magic "SLMSSH1\0"
 *        8     4  kind, little-endian: 1 host key, 2 user file
 *       12     4  payload length in bytes, little-endian
 *       16    32  SHA-256 over bytes 0..15 and the payload
 *       48     n  payload
 *
 * The checksum finds a truncated, overwritten or mixed-up file. It is not
 * a signature: whoever can write the ESP can write a matching one
 * (docs/security.md, "SSH host key and user file on the Jetson").
 *
 * Rules the kernel side keeps:
 *   - Sizes are bounded here and checked by the stub before a byte is
 *     kept, and again by boot_ssh_take() before a byte is used.
 *   - A file that is there but fails any check is refused as a whole:
 *     never replaced by a generated key, never used in part.
 *   - The bytes never enter the VFS. host_key.c and passwd.c keep them in
 *     kernel memory; nothing under /boot, /sys or /mnt/files holds them.
 *   - boot_ssh_take() zeroes the record's copy.
 *
 * The record lives in .data (non-zero initialiser), like
 * slmos_boot_entropy: the stub writes it in the image UEFI loaded, before
 * the image is copied to the link address and before .bss is cleared.
 * Every entry path other than the UEFI stub leaves BOOT_SSH_NOT_UEFI, and
 * sshd then keeps its files on /mnt/files as before (Pi 5: the SD card).
 *
 * Copies of the host key: the kernel's is in host_key.c. On the stub's
 * caches-on copy path the stub wipes the loaded image's record after the
 * copy, and every EFI_STUB_ABORT return wipes it first. On the boot.S
 * caches-off fallback the loaded image is the copy source, so boot.S
 * zeroes the file bytes of its record right after the copy loop
 * (boot_ssh_layout.h). Either way kernel_main checks the loaded image's
 * record before the PMM hands that memory out, and prints the result
 * (boot_ssh_loaded_copy_check()).
 *
 * No kernel headers beyond the C ones, so the stub can include it.
 */
#ifndef BOOT_SSH_H
#define BOOT_SSH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_ssh_layout.h"

#define BOOT_SSH_HDR_LEN            48u
#define BOOT_SSH_MAGIC              "SLMSSH1"   /* 8 bytes with its NUL */
#define BOOT_SSH_MAGIC_LEN          8u

#define BOOT_SSH_KIND_HOST_KEY      1u
#define BOOT_SSH_KIND_PASSWD        2u

/* Payload bounds. The host key is exactly its length; the user file is at
 * most what passwd.c reads in one piece (PASSWD_FILE_MAX_BYTES - 1,
 * asserted equal there). */
#define BOOT_SSH_KEY_PAYLOAD_LEN    64u
#define BOOT_SSH_PASSWD_PAYLOAD_MAX 2303u

#define BOOT_SSH_KEY_FILE_MAX       (BOOT_SSH_HDR_LEN + BOOT_SSH_KEY_PAYLOAD_LEN)
#define BOOT_SSH_PASSWD_FILE_MAX    (BOOT_SSH_HDR_LEN + BOOT_SSH_PASSWD_PAYLOAD_MAX)

/* Where the stub looks, for the messages. */
#define BOOT_SSH_KEY_ESP_PATH       "\\slmos\\ssh\\host_ed25519_key"
#define BOOT_SSH_PASSWD_ESP_PATH    "\\slmos\\ssh\\passwd"

enum boot_ssh_status {
    /* Not a UEFI-direct boot: the stub never ran. The initialiser. */
    BOOT_SSH_NOT_UEFI   = 1,
    /* No such file on the boot partition (or no \slmos\ssh at all). */
    BOOT_SSH_ABSENT     = 2,
    /* The file is there and the firmware could not read it. */
    BOOT_SSH_READ_ERROR = 3,
    /* The file is larger than its bound; none of it was kept. */
    BOOT_SSH_TOO_BIG    = 4,
    /* `len` bytes of the file are in the record, not yet checked. */
    BOOT_SSH_READ       = 5,
    /* boot_ssh_take() checked it, handed the payload over and zeroed the
     * record's copy. */
    BOOT_SSH_TAKEN      = 6,
    /* boot_ssh_take() refused it (`verdict` says why) and zeroed it. */
    BOOT_SSH_REFUSED    = 7,
    /* The firmware failed before the stub could tell whether the file is
     * there (the boot volume could not be found or opened): `efi_status`
     * has the firmware's status. Not "absent": the kernel refuses it. */
    BOOT_SSH_UNDETERMINED = 8,
    /* \slmos\ssh holds the install marker (BOOT_SSH_INSTALL_MARKER): a
     * replacement of the two files was started and not finished, so they
     * may be one old and one new file. Neither was read; the kernel
     * refuses both. */
    BOOT_SSH_PARTIAL    = 9,
};

/*
 * The install marker: scripts/jetson-uefi-deploy.sh creates this file in
 * \slmos\ssh before it changes either file there and deletes it after
 * the last change has been read back from the drive. While it exists the
 * stub reads neither file (efi_ssh.c spells the same name in UTF-16;
 * scripts/tests/test-jetson-uefi-deploy.sh checks the three agree).
 */
#define BOOT_SSH_INSTALL_MARKER "installing"

struct boot_ssh_file {
    uint32_t status;        /* enum boot_ssh_status */
    uint32_t len;           /* file bytes in the data array */
    uint64_t efi_status;    /* the firmware call's result, for the log */
    uint32_t verdict;       /* enum boot_ssh_verdict, once checked */
    uint32_t pad;
};

struct boot_ssh_record {
    struct boot_ssh_file key;
    struct boot_ssh_file passwd;
    /* One byte more than the bound, so the stub can tell a file of
     * exactly the bound from a larger one without asking its size. */
    uint8_t key_data[BOOT_SSH_KEY_FILE_MAX + 1u];
    uint8_t passwd_data[BOOT_SSH_PASSWD_FILE_MAX + 1u];
};

/* boot.S zeroes the loaded image's file bytes by these two numbers. */
_Static_assert(offsetof(struct boot_ssh_record, key_data) == BOOT_SSH_REC_DATA_OFF,
               "boot_ssh_layout.h: BOOT_SSH_REC_DATA_OFF is not where key_data starts");
_Static_assert(sizeof(struct boot_ssh_record) == BOOT_SSH_REC_SIZE,
               "boot_ssh_layout.h: BOOT_SSH_REC_SIZE is not the record's size");
_Static_assert(BOOT_SSH_REC_DATA_OFF % 8 == 0 && BOOT_SSH_REC_SIZE % 8 == 0 &&
               alignof(struct boot_ssh_record) >= 8,
               "boot.S clears the record's file bytes in aligned 8-byte stores");

/* Why a file was refused. BOOT_SSH_V_OK: it was not. */
enum boot_ssh_verdict {
    BOOT_SSH_V_OK = 0,
    BOOT_SSH_V_READ_ERROR,  /* the firmware's Open or Read failed */
    BOOT_SSH_V_TOO_BIG,     /* larger than the bound for its kind */
    BOOT_SSH_V_SHORT,       /* shorter than the 48-byte header */
    BOOT_SSH_V_MAGIC,       /* not an SLM-OS SSH state file */
    BOOT_SSH_V_KIND,        /* a file of the other kind */
    BOOT_SSH_V_LENGTH,      /* header length and file size disagree */
    BOOT_SSH_V_PAYLOAD_LEN, /* payload length not allowed for its kind */
    BOOT_SSH_V_CHECKSUM,    /* SHA-256 mismatch */
    BOOT_SSH_V_CONTENT,     /* the consumer's own check of the payload */
    BOOT_SSH_V_UNDETERMINED,/* the firmware could not say whether it exists */
    BOOT_SSH_V_PARTIAL,     /* an install of the two files was not finished */
};

/* A short phrase for the boot log. Never NULL. */
const char *boot_ssh_verdict_str(uint32_t verdict);

/*
 * Check one whole file against the envelope rules for `kind`. On
 * BOOT_SSH_V_OK *payload points into `file` and *payload_len is its
 * length. Pure: reads `file` only.
 */
enum boot_ssh_verdict boot_ssh_envelope_check(const uint8_t *file, size_t len,
                                              uint32_t kind,
                                              const uint8_t **payload,
                                              size_t *payload_len);

/* Result of boot_ssh_take(). */
enum boot_ssh_take {
    BOOT_SSH_TAKE_OK      = 0,  /* payload copied to the caller */
    BOOT_SSH_TAKE_ABSENT  = 1,  /* no such file on the boot partition */
    BOOT_SSH_TAKE_REFUSED = 2,  /* there, and refused: see the verdict */
    BOOT_SSH_TAKE_NOT_UEFI = 3, /* the stub never ran */
};

#if defined(PLATFORM_RASPI5) || defined(PLATFORM_X86_64)
/* No EFI stub on these platforms: sshd's files are on /mnt/files. */
static inline bool boot_ssh_active(void) { return false; }
#else
/* Defined in kernel/src/boot_ssh.c, in .data. */
extern struct boot_ssh_record slmos_boot_ssh;

/*
 * True when the EFI stub ran, so the host key and the user file come from
 * the boot partition and live in kernel memory (not on /mnt/files).
 * Reads a word that boot_ssh_latch_source() set, not the record, so it
 * may be called from any task without a lock.
 */
bool boot_ssh_active(void);

/*
 * Record whether the stub ran (from slmos_boot_ssh's key status), for
 * boot_ssh_active(). kernel_main calls it once, before the other CPUs
 * start and before any task exists; until then boot_ssh_active() is
 * false. The test kernel calls it again after it replaces the record.
 */
void boot_ssh_latch_source(void);

/*
 * Hand over the payload of the file of `kind`, once. Copies it to `out`
 * (at most `cap` bytes; a payload that does not fit is refused), sets
 * *len, and zeroes the record's copy whatever the outcome. A second call
 * for the same kind reports the first call's outcome with *len = 0.
 * *verdict (may be NULL) is the reason for BOOT_SSH_TAKE_REFUSED and
 * *efi_status (may be NULL) the firmware's status for a read error or an
 * undetermined file.
 */
enum boot_ssh_take boot_ssh_take(struct boot_ssh_record *rec, uint32_t kind,
                                 uint8_t *out, size_t cap, size_t *len,
                                 uint32_t *verdict, uint64_t *efi_status);

/* Mark a taken file refused after all: the consumer's own check of the
 * payload failed (BOOT_SSH_V_CONTENT). For the report only. */
void boot_ssh_mark_content_refused(struct boot_ssh_record *rec, uint32_t kind);

/* Zero both files' bytes and lengths. The statuses are kept, except that
 * BOOT_SSH_READ becomes BOOT_SSH_ABSENT: nothing is left to take. Used
 * by the stub when the image goes back to the firmware or has been copied. */
void boot_ssh_wipe(struct boot_ssh_record *rec);

/*
 * Where the stub filled the record: the address of slmos_boot_ssh in the
 * image as UEFI loaded it, set by efi_ssh_load(). In .data (non-zero
 * initialiser BOOT_SSH_LOADED_AT_NONE), so it survives the copy to the
 * link address like the record.
 */
#define BOOT_SSH_LOADED_AT_NONE 1u
extern uint64_t slmos_boot_ssh_loaded_at;

/*
 * Count the non-zero file bytes left in the loaded image's record
 * (bytes BOOT_SSH_REC_DATA_OFF .. BOOT_SSH_REC_SIZE at `loaded_at`).
 * Returns false, touching nothing, when there is no such second copy
 * (the stub did not read files, or the image runs where it was loaded).
 * For kernel_main, before vmm_init and pmm_init: the memory is read as
 * the boot code left it and nothing has been allocated from it yet.
 */
bool boot_ssh_loaded_copy_check(uint64_t loaded_at,
                                const struct boot_ssh_record *running,
                                size_t *nonzero);
#endif

#endif /* BOOT_SSH_H */
