/*
 * host_key.h - Ed25519 host-key generation + persistence.
 *
 * On first boot of an `NET_SSHD=ON` kernel, generates an Ed25519
 * keypair and persists it under `/mnt/files/etc/ssh/`. On subsequent
 * boots, loads the existing keypair so the SSH host-key fingerprint
 * is stable across reboots.
 *
 * File layout under `/mnt/files/etc/ssh/`:
 *
 *   host_ed25519_key      32-byte raw Ed25519 seed (private)
 *   host_ed25519_key.pub  "ssh-ed25519 <base64-of-rfc4253-blob> SLM-OS\n"
 *
 * Atomic persist: write to `host_ed25519_key.tmp`, then `rename` to
 * the final path. A power loss mid-write therefore leaves either the
 * pre-existing key or the new key — never a torn half.
 *
 * The private-key format is intentionally a 32-byte raw seed and NOT
 * OpenSSH's PEM-wrapped `BEGIN OPENSSH PRIVATE KEY` envelope. SLM-OS
 * doesn't need PEM compatibility — only the kernel reads this file.
 * The public-key file IS OpenSSH-compatible so an operator can
 * `cat host_ed25519_key.pub >> ~/.ssh/known_hosts` directly.
 *
 * #199b (this sub-ticket). #199c will replace the ephemeral key in
 * sshd_start with a call to host_key_load_or_generate.
 */

#ifndef SLMOS_HOST_KEY_H
#define SLMOS_HOST_KEY_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define HOST_KEY_PRIV_LEN          32u   /* Ed25519 seed */
#define HOST_KEY_PUB_LEN           32u   /* Ed25519 public key */
#define HOST_KEY_RAW_BUF_LEN       (HOST_KEY_PRIV_LEN + HOST_KEY_PUB_LEN)

/* SHA-256 fingerprint, base64-encoded without padding, plus the
 * "SHA256:" prefix. 32 raw bytes → 43 base64 chars. */
#define HOST_KEY_FINGERPRINT_MAX   64u

enum host_key_result {
    HOST_KEY_OK              = 0,
    HOST_KEY_E_NO_MOUNT      = -1,   /* /mnt/files not available */
    HOST_KEY_E_GENERATE      = -2,   /* wc_ed25519_make_key failed */
    HOST_KEY_E_PERSIST       = -3,   /* file write / rename failed */
    HOST_KEY_E_LOAD          = -4,   /* file present, but the read failed
                                        (#1609). The only result that a
                                        later attempt can change: sshd's
                                        autostart tries again (#1719) */
    HOST_KEY_E_BAD_ARG       = -5,
    HOST_KEY_E_PUB_FILE      = -6,   /* key saved, but not its .pub file */
    HOST_KEY_E_ENTROPY       = -7,   /* a new key was needed, and the boot's
                                        entropy is jitter-only (#1648):
                                        nothing generated, nothing written */
    HOST_KEY_E_DAMAGED       = -8,   /* file present, and its size (asked for,
                                        the bytes are not read) is not
                                        HOST_KEY_RAW_BUF_LEN (#1609): asking
                                        again gives the same */
};

/*
 * Load the host key from `/mnt/files/etc/ssh/host_ed25519_key`. If
 * absent, generates a new keypair and persists it before returning.
 * A key that could not be saved is returned all the same, with a console
 * line: sshd works, but the next boot generates another key.
 *
 * Only a missing file (LFS_ERR_NOENT) counts as absent. A key file that
 * is there but cannot be read gives HOST_KEY_E_LOAD, and one that is not
 * HOST_KEY_RAW_BUF_LEN bytes gives HOST_KEY_E_DAMAGED; both print a console
 * line and leave the file as it is: a new key would change the server's
 * fingerprint (#1609). sshd then does not start; `sshd regenerate-host-key`
 * replaces the key on purpose. The two differ in what a second attempt can
 * do: a failed read may succeed next time (one bad card read, or all of the
 * mount's file handles in use), a file of the wrong size stays that size.
 * sshd's autostart therefore retries HOST_KEY_E_LOAD and nothing else
 * (#1719, sshd_autostart.c).
 *
 * Entropy (#1648): a new key is generated only on a seeded boot
 * (rng_boot_entropy_ok: hardware TRNG or firmware seed). On a
 * jitter-only boot a missing key, or no /mnt/files mount, gives
 * HOST_KEY_E_ENTROPY and the [RNG] refusal line, and writes nothing.
 * HOST_KEY_E_ENTROPY is never a read failure (that is HOST_KEY_E_LOAD).
 * An existing key still loads on a jitter-only boot: loading takes no
 * random bytes, and Ed25519 signing is deterministic (RFC 8032; wolfCrypt's
 * wc_ed25519_sign_msg takes no RNG). sshd_start refuses such a boot
 * anyway, before it loads the key, because every session's
 * curve25519 KEX key comes from the DRBG.
 *
 * `priv_pub_out` must be at least HOST_KEY_RAW_BUF_LEN bytes; on
 * success it's populated with [32-byte private seed][32-byte public].
 * Returns 0 on success.
 *
 * Concurrency: callers must serialize among themselves; the function
 * does not take a mount-level lock. In practice sshd_start is the
 * only caller and runs once per boot.
 */
int host_key_load_or_generate(uint8_t priv_pub_out[HOST_KEY_RAW_BUF_LEN]);

/*
 * Force regeneration: generates a new pair and replaces the key files.
 * Useful for compromise recovery / testing via the
 * `sshd regenerate-host-key` shell verb.
 *
 * HOST_KEY_E_PERSIST: the new key could not be saved. The old key files are
 * unchanged, unless only the last sync of the rename failed: then the new key
 * may be there. Never a torn one. The pair in priv_pub_out must not be used.
 * HOST_KEY_E_PUB_FILE: the new key is saved and valid, its .pub file is not.
 * HOST_KEY_E_ENTROPY: the boot is jitter-only (#1648); the old key files are
 * unchanged and nothing was generated.
 */
int host_key_regenerate(uint8_t priv_pub_out[HOST_KEY_RAW_BUF_LEN]);

/*
 * Compute the OpenSSH-compatible SHA-256 fingerprint of the current
 * (or supplied) public key. Format: "SHA256:<base64-without-padding>".
 *
 * `out` must be at least HOST_KEY_FINGERPRINT_MAX bytes. On success
 * the buffer is NUL-terminated.
 */
int host_key_fingerprint(const uint8_t pub[HOST_KEY_PUB_LEN],
                         char *out, size_t cap);

/* The SSH test fixture's own key pair and their temporary files,
 * mount-relative under /mnt/files. Only a test kernel ever opens them
 * (host_key.c). */
#define HOST_KEY_TEST_FILE_LFS     "/etc/ssh/host_ed25519_key.ktest"
#define HOST_KEY_TEST_TMP_LFS      "/etc/ssh/host_ed25519_key.ktest.tmp"
#define HOST_KEY_TEST_PUB_LFS      "/etc/ssh/host_ed25519_key.ktest.pub"
#define HOST_KEY_TEST_PUB_TMP_LFS  "/etc/ssh/host_ed25519_key.ktest.pub.tmp"

#if defined(ENABLE_BOOT_TESTS)
/*
 * Test hook (test kernels only, #1648): `fn` runs after a new key is
 * generated and before the entropy class is checked again and the key
 * is saved, so a test can demote the class in that window (as a TRNG
 * read failure during key generation does). NULL clears it.
 */
void host_key_test_set_after_generate_hook(void (*fn)(void));

/*
 * Test hook (test kernels only, #1719): `fn` gets the result of the read
 * of a stored key whose size was right (the byte count, or a negative
 * LittleFS error) and returns what the loader is to see in its place, so
 * a test can make that one read fail or come back short. NULL clears it.
 */
void host_key_test_set_read_result_hook(int (*fn)(int n));

/* The key file the running task's calls use, mount-relative: the fixture's
 * own for a task of the SSH test fixture (sshd_test.h), the host key for
 * every other task. */
const char *host_key_test_file(void);
#else
/* Production kernels compile the test files too, but have no hook:
 * there the setters do nothing. */
static inline void host_key_test_set_after_generate_hook(void (*fn)(void))
{
    (void)fn;
}
static inline void host_key_test_set_read_result_hook(int (*fn)(int n))
{
    (void)fn;
}
#endif

#endif /* SLMOS_HOST_KEY_H */
