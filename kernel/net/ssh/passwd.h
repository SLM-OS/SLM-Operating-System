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
    PASSWD_E_BUSY          = -12,   /* no turn for the scrypt derivation
                                       within the wait: nothing was checked
                                       (#1838) */
    PASSWD_E_NOMEM         = -13,   /* scrypt got no memory: nothing was
                                       checked (#1838) */
    PASSWD_E_CANCELLED     = -14,   /* the caller's `cancelled` said stop
                                       while it waited: nothing was checked */
};

/* How long adduser / passwd / passwd_verify wait for their turn to derive
 * a hash (one derivation runs at a time, #1838) before PASSWD_E_BUSY. The
 * time a login may take (sshd's pre-auth deadline; sshd.c asserts that the
 * two are equal). */
#define PASSWD_KDF_WAIT_MS       60000u

/* True for the results that say the password was not checked at all, as
 * opposed to checked and wrong. */
static inline bool passwd_result_not_checked(int rc)
{
    return rc == PASSWD_E_BUSY || rc == PASSWD_E_NOMEM ||
           rc == PASSWD_E_CANCELLED;
}

/* Counters of the one-at-a-time scrypt queue, since boot. */
struct passwd_kdf_stats {
    uint32_t runs;      /* turns taken: derivations, and the memory check
                           made for an unknown user */
    uint32_t waited;    /* of runs: had to wait for another one */
    uint32_t busy;      /* PASSWD_E_BUSY results */
    uint32_t nomem;     /* PASSWD_E_NOMEM results */
    uint32_t evicted;   /* places dropped because their task was gone
                           (killed while it waited) */
    uint32_t cancelled; /* PASSWD_E_CANCELLED results */
    uint32_t queued;    /* waiting now */
};
void passwd_kdf_get_stats(struct passwd_kdf_stats *out);

/*
 * The limit on a check, given by its caller (sshd: the login's pre-auth
 * deadline). The check takes its turn only while less than `limit_ticks`
 * timer counts have passed since count `start`: a limit that has run out
 * (also one that had run out before the call) gives PASSWD_E_BUSY and no
 * derivation starts. `cancelled`, if set, is asked on every look at the
 * queue (every 10 ms); true ends the wait with PASSWD_E_CANCELLED. A timer
 * frequency of 0 (timer not up) never runs out.
 */
struct passwd_wait {
    uint64_t start;
    uint64_t limit_ticks;
    bool   (*cancelled)(void *ctx);
    void    *ctx;
};

/* Whether w's limit has run out at timer count `now`. */
bool passwd_wait_over(const struct passwd_wait *w, uint64_t now);

/* True iff at least one user is provisioned in /mnt/files/etc/passwd.
 * Used by the SSH auth callback to enforce the bootstrap gate. */
bool passwd_any_users(void);

/* Verify `password` against the stored hash for `username`. Returns
 * PASSWD_OK on a constant-time match, PASSWD_E_WRONG on mismatch,
 * PASSWD_E_NOT_FOUND if the user doesn't exist, PASSWD_E_IO if the
 * file could not be read. One scrypt derivation runs at a time (#1838):
 * the call sleeps until its turn, first come first served, for at most
 * PASSWD_KDF_WAIT_MS. PASSWD_E_BUSY (no turn in that time) and
 * PASSWD_E_NOMEM (scrypt got no memory) mean the password was not checked;
 * a caller must not report them as a wrong password. Task context only.
 *
 * An unknown user takes a turn in the same queue and has the memory for a
 * derivation checked (allocated and freed, nothing derived), so that
 * PASSWD_E_BUSY and PASSWD_E_NOMEM do not depend on whether the name exists.
 * PASSWD_E_NOT_FOUND still comes back sooner than PASSWD_E_WRONG, by one
 * scrypt's time (docs/security.md "Hardening"). */
int passwd_verify(const char *username, const char *password);

/* The same with the caller's own bound on the wait, in ms from now.
 * 0 is a probe: one look, the turn is taken only if it is free now. */
int passwd_verify_wait(const char *username, const char *password,
                       uint32_t wait_ms);

/* The same with a limit that began before the call and a way to cancel the
 * wait (struct passwd_wait above). Unlike the probe, a limit that has
 * already run out never takes the turn. */
int passwd_verify_until(const char *username, const char *password,
                        const struct passwd_wait *w);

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
/* Tests: called by the task whose turn it is, right before its scrypt
 * derivation, with the turn held (#1838). */
extern void (*passwd_test_kdf_hook)(void);
/* Tests: called by the task at the head of the queue after it found its
 * limit not run out and right before it tries to take the turn; stands in
 * for a task that is preempted there. */
extern void (*passwd_test_before_turn_hook)(void);
/* Tests: fill the queue with `n` places (at most its capacity) whose task
 * is `owner` (a kill_defer_task_token() value). Returns how many fit. */
uint32_t passwd_test_queue_fill(uint32_t n, uint64_t owner);
/* Tests: the queue's capacity. */
uint32_t passwd_test_queue_cap(void);
/* Tests: the scrypt cost (log2 N) of hashes adduser / passwd make. A sweep
 * that changes a password once per failing read takes ~10 s per hash at
 * N=2^15 under QEMU TCG. Verify uses the N stored in each line. */
extern int passwd_test_log2_n;
#endif

#endif /* SLMOS_SSH_PASSWD_H */
