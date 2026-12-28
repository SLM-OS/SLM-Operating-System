/*
 * passwd.h - User database + password verification for SSH.
 *
 * Backed by /mnt/files/etc/passwd with one line per user. PHC-style
 * KDF-encoded password field:
 *
 *     username:$scrypt$N=2^N,r=8,p=1$<salt-b64>$<hash-b64>:uid:home
 *
 * Read on every SSH auth attempt — small file (≤ MAX_PASSWD_USERS
 * users), well-cached at the littlefs layer; the per-auth cost is
 * dominated by the KDF compute (intentional: makes offline guessing
 * expensive).
 *
 * **scrypt parameters** start at N=2^15 (32 MB), r=8, p=1 — the floor
 * documented in RFC 7914 and OWASP password-storage cheat sheet's
 * "second recommendation". Kept in `kernel/include/config.h` so a
 * platform with tighter RAM can lower N to 2^14 (16 MB) at build time
 * without touching this file's defaults.
 *
 * **Bootstrap gate.** Until at least one user exists (passwd file
 * absent or empty), SSH auth refuses every attempt with an explicit
 * "no users provisioned — run `passwd root` on the console" message.
 * Console (UART) sessions bypass the gate because that's the only
 * way to bootstrap.
 */

#ifndef SLMOS_SSH_PASSWD_H
#define SLMOS_SSH_PASSWD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PASSWD_MAX_USERNAME_LEN  32u
#define PASSWD_MAX_PASSWORD_LEN  128u
#define PASSWD_SALT_LEN          16u
#define PASSWD_HASH_LEN          32u

/* scrypt cost parameters — RFC 7914 floor / OWASP "second
 * recommendation". Backed by the dedicated 48 MB wolfssl heap in
 * `kernel/net/ssh/wolf_heap.c`; XMALLOC there routes through a
 * pool sized to satisfy the 32 MB working buffer this cost
 * requires. */
#define PASSWD_SCRYPT_LOG2_N     15  /* N = 2^15 = 32768  ~= 32 MB */
#define PASSWD_SCRYPT_R          8
#define PASSWD_SCRYPT_P          1

enum passwd_result {
    PASSWD_OK              = 0,
    PASSWD_E_BAD_ARG       = -1,
    PASSWD_E_NOT_FOUND     = -2,
    PASSWD_E_WRONG         = -3,    /* password mismatch */
    PASSWD_E_IO            = -4,    /* VFS read/write failed */
    PASSWD_E_FULL          = -5,    /* MAX_PASSWD_USERS reached */
    PASSWD_E_EXISTS        = -6,    /* adduser of existing name */
    PASSWD_E_LAST_USER     = -7,    /* deluser of the only remaining user */
    PASSWD_E_FORMAT        = -8,    /* malformed passwd line */
    PASSWD_E_KDF           = -9,    /* scrypt computation failure */
    PASSWD_E_COST          = -10,   /* stored entry's cost factor exceeds
                                       what this build supports */
    PASSWD_E_TOO_BIG       = -11,   /* the file is larger than one read:
                                       a change would drop the rest */
    PASSWD_E_REFUSED       = -12,   /* #1400: the boot partition's user file
                                       was refused at boot; nothing is used
                                       from it and nothing changed */
};

/*
 * Boot-partition store (#1400, boot_ssh.h). On a UEFI-direct boot
 * (Jetson) /mnt/files is a RAM disk, so the user file is not kept there:
 * the EFI stub read \slmos\ssh\passwd from the boot partition and
 * passwd.c keeps its text in kernel memory. On such a boot adduser,
 * passwd and deluser change that copy and their effect lasts until the
 * next reboot (passwd_changes_last_until_reboot()). A file that is there
 * and fails a check is refused as a whole: passwd_any_users() is false,
 * passwd_verify() and every change return PASSWD_E_REFUSED. Everywhere
 * else (Pi 5, a direct QEMU boot) the file is /mnt/files/etc/passwd and
 * none of this applies.
 */
bool passwd_changes_last_until_reboot(void);

/*
 * Print where the users come from, once, in the boot log
 * (sshd_autostart() calls it on every boot of an sshd image). A no-op
 * where the file is on /mnt/files.
 */
void passwd_boot_report(void);

/* True iff at least one user is provisioned: in /mnt/files/etc/passwd,
 * or after a UEFI-direct boot in the in-memory store (#1400).
 * Used by the SSH auth callback to enforce the bootstrap gate. */
bool passwd_any_users(void);

/* Verify `password` against the stored hash for `username`. Returns
 * PASSWD_OK on a constant-time match, PASSWD_E_WRONG on mismatch,
 * PASSWD_E_NOT_FOUND if the user doesn't exist, PASSWD_E_IO if the
 * file could not be read. */
int passwd_verify(const char *username, const char *password);

/*
 * adduser / passwd / deluser read the whole file, change one line and
 * replace the file (/etc/passwd.tmp, then a rename over /etc/passwd).
 * Only a missing file (LFS_ERR_NOENT) counts as no users. A file that
 * cannot be read gives PASSWD_E_IO and one larger than the read buffer
 * PASSWD_E_TOO_BIG, and nothing is written (#1609). One change runs at a
 * time, and a `kill` of the task waits until the change has ended. A
 * power cut leaves the old file or the new one, whole.
 */

/* Add a user with the given password. Generates a random salt via
 * `rng_get_bytes` and stores the scrypt hash. Returns PASSWD_OK or a
 * negative error. */
int passwd_adduser(const char *username, const char *password);

/* Change an existing user's password. The caller may verify the
 * current password first (passwd_verify) — this function only writes
 * the new hash. */
int passwd_set(const char *username, const char *new_password);

/* Remove a user. Refuses to remove the last remaining user
 * (PASSWD_E_LAST_USER) so the daemon can't lock the operator out. */
int passwd_deluser(const char *username);

#if defined(ENABLE_BOOT_TESTS)
/* Tests: called by adduser / passwd / deluser right after the new file
 * (/etc/passwd.tmp) is opened, before anything is written to it. */
extern void (*passwd_test_tmp_open_hook)(void);
/* Tests: the scrypt cost (log2 N) of hashes adduser / passwd make. A sweep
 * that changes a password once per failing read takes ~10 s per hash at
 * N=2^15 under QEMU TCG. Verify uses the N stored in each line. */
extern int passwd_test_log2_n;
#if !defined(PLATFORM_RASPI5) && !defined(PLATFORM_X86_64)
/* Tests: forget the boot-partition store's state, so a test can put a
 * record in slmos_boot_ssh and have it taken again (#1400). */
void passwd_test_boot_store_reset(void);
/* Tests: no byte of the in-memory list is left behind its end (after a
 * deluser), and the content check's scratch area holds nothing (#1400). */
bool passwd_test_boot_store_tail_is_zero(void);
bool passwd_test_boot_scratch_is_zero(void);
#endif
#endif

#endif /* SLMOS_SSH_PASSWD_H */
