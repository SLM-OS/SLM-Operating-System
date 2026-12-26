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
 *
 * UEFI-direct boots (Jetson, #1400): /mnt/files is a RAM disk there, so
 * none of the files above exist. The key comes from the record the EFI
 * stub filled from the boot partition (boot_ssh.h) and stays in kernel
 * memory; a key generated or regenerated on the board lasts until the
 * next reboot; a refused file is never replaced (HOST_KEY_E_LOAD).
 * host_key_origin() says which of these holds.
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
    HOST_KEY_E_LOAD          = -4,   /* file present but unreadable or
                                        the wrong size (#1609) */
    HOST_KEY_E_BAD_ARG       = -5,
    HOST_KEY_E_PUB_FILE      = -6,   /* key saved, but not its .pub file */
    HOST_KEY_E_ENTROPY       = -7,   /* a new key was needed, and the boot's
                                        entropy is jitter-only (#1648):
                                        nothing generated, nothing written */
};

/*
 * Load the host key from `/mnt/files/etc/ssh/host_ed25519_key`. If
 * absent, generates a new keypair and persists it before returning.
 * A key that could not be saved is returned all the same, with a console
 * line: sshd works, but the next boot generates another key.
 *
 * Only a missing file (LFS_ERR_NOENT) counts as absent. A key file that
 * is there but cannot be read, or is not HOST_KEY_RAW_BUF_LEN bytes,
 * gives HOST_KEY_E_LOAD with a console line and is left as it is: a new
 * key would change the server's fingerprint (#1609). sshd then does not
 * start; `sshd regenerate-host-key` replaces the key on purpose.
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

/*
 * Boot-partition store (#1400, boot_ssh.h). On a UEFI-direct boot
 * (Jetson) /mnt/files is a RAM disk, so the key is not kept there: the
 * EFI stub read \slmos\ssh\host_ed25519_key from the boot partition and
 * host_key.c keeps it in kernel memory. On such a boot:
 *
 *   host_key_load_or_generate()  returns the boot partition's key. With no
 *       file there it generates one that lasts until the next reboot and
 *       says so on the console at every boot. A file that is there and
 *       fails a check gives HOST_KEY_E_LOAD: refused, never replaced.
 *   host_key_regenerate()        makes a key that lasts until the next
 *       reboot; the boot partition's file is not changed (SLM-OS cannot
 *       write it) and is read again at the next boot.
 *
 * host_key_origin() says which of these the current key is, for `sshd
 * fingerprint` and the shell's notes. Everywhere else (Pi 5, a direct
 * QEMU boot) it is HOST_KEY_ORIGIN_FILES and nothing above applies.
 */
enum host_key_origin {
    HOST_KEY_ORIGIN_FILES = 0,      /* /mnt/files/etc/ssh, as before #1400 */
    HOST_KEY_ORIGIN_BOOT_PARTITION, /* read from the ESP at boot */
    HOST_KEY_ORIGIN_THIS_BOOT,      /* made on this boot; gone at reboot */
    HOST_KEY_ORIGIN_REFUSED,        /* the ESP's file was refused; no key */
    HOST_KEY_ORIGIN_NONE,           /* no file on the ESP, none made yet */
};
enum host_key_origin host_key_origin(void);

/*
 * Print where the host key comes from, once, in the boot log
 * (sshd_autostart() calls it on every boot of an sshd image, whether or
 * not sshd then starts). Takes the stub's record; generates nothing. A
 * no-op where the key is on /mnt/files.
 */
void host_key_boot_report(void);

#if defined(ENABLE_BOOT_TESTS)
/* Test kernels: forget the boot-partition store's state, so a test can
 * put a record in slmos_boot_ssh and have it taken again. */
void host_key_test_boot_store_reset(void);
/* True when the calling task holds the boot-partition store's lock; the
 * hook is called on every entry to the store's take and make steps
 * (#1400 review C9: they must run under that lock). */
bool host_key_test_boot_lock_is_held(void);
extern void (*host_key_test_boot_store_hook)(void);
#endif

#if defined(ENABLE_BOOT_TESTS)
/*
 * Test hook (test kernels only, #1648): `fn` runs after a new key is
 * generated and before the entropy class is checked again and the key
 * is saved, so a test can demote the class in that window (as a TRNG
 * read failure during key generation does). NULL clears it.
 */
void host_key_test_set_after_generate_hook(void (*fn)(void));
#else
/* Production kernels compile the test files too (the linker drops them):
 * there the hook does nothing. */
static inline void host_key_test_set_after_generate_hook(void (*fn)(void))
{
    (void)fn;
}
#endif

#endif /* SLMOS_HOST_KEY_H */
