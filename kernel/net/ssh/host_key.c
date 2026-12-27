/*
 * host_key.c - Ed25519 host-key generation + persistence.
 *
 * Sits between sshd.c and the littlefs VFS mounted at /mnt/files.
 * Mirrors the read/write pattern in blob_autoload.c (atomic .tmp +
 * rename). See `host_key.h` for the API contract.
 */

#include "host_key.h"

#include "littlefs_slm.h"
#include "rng.h"
#include "sha256.h"
#include "string.h"
#include "uart.h"
#include "vfs.h"

#include "lfs.h"   /* LFS_ERR_EXIST for ensure_dirs error filtering */

#include <wolfssl/wolfcrypt/ed25519.h>
#include <wolfssl/wolfcrypt/random.h>

/* Pin the SLM-OS on-disk layout to wolfSSL's constant. If a future
 * wolfSSL version were to change ED25519_KEY_SIZE the build would
 * trip here instead of silently mis-sizing the persisted seed. */
_Static_assert(ED25519_KEY_SIZE == HOST_KEY_PRIV_LEN,
               "wolfSSL Ed25519 seed size diverged from SLM-OS layout");
_Static_assert(ED25519_PUB_KEY_SIZE == HOST_KEY_PUB_LEN,
               "wolfSSL Ed25519 public-key size diverged from SLM-OS layout");

/* All host-key state lives under /mnt/files/etc/ssh/.
 *
 * The VFS prefix "/mnt/files" is stripped by vfs_get_mount_ctx — the
 * paths we hand to littlefs_* are mount-relative (e.g. "/etc/ssh/...").
 */
#define HOSTKEY_MNT_PREFIX        "/mnt/files"
#define HOSTKEY_DIR_LFS           "/etc"
#define HOSTKEY_SUBDIR_LFS        "/etc/ssh"
#define HOSTKEY_FILE_LFS          "/etc/ssh/host_ed25519_key"
#define HOSTKEY_TMP_LFS           "/etc/ssh/host_ed25519_key.tmp"
#define HOSTKEY_PUB_LFS           "/etc/ssh/host_ed25519_key.pub"
#define HOSTKEY_PUB_TMP_LFS       "/etc/ssh/host_ed25519_key.pub.tmp"

#if defined(ENABLE_BOOT_TESTS)
#include "sshd_test.h"

/* Test kernels only: a task of the SSH test fixture (sshd_test.h) loads,
 * makes and saves the fixture's own key pair and never opens the host key.
 * Every other task gets the real files, as in a production image, where
 * these four are the constants above. */
static const char *hk_file(void)
{
    return sshd_test_fixture_task() ? HOST_KEY_TEST_FILE_LFS : HOSTKEY_FILE_LFS;
}

static const char *hk_tmp(void)
{
    return sshd_test_fixture_task() ? HOST_KEY_TEST_TMP_LFS : HOSTKEY_TMP_LFS;
}

static const char *hk_pub(void)
{
    return sshd_test_fixture_task() ? HOST_KEY_TEST_PUB_LFS : HOSTKEY_PUB_LFS;
}

static const char *hk_pub_tmp(void)
{
    return sshd_test_fixture_task() ? HOST_KEY_TEST_PUB_TMP_LFS : HOSTKEY_PUB_TMP_LFS;
}

const char *host_key_test_file(void)
{
    return hk_file();
}
#else
#define hk_file()     HOSTKEY_FILE_LFS
#define hk_tmp()      HOSTKEY_TMP_LFS
#define hk_pub()      HOSTKEY_PUB_LFS
#define hk_pub_tmp()  HOSTKEY_PUB_TMP_LFS
#endif

/* ---------------------------------------------------------------- */
/* Base64 encoder (no padding, URL-safe variant disabled)            */
/* ---------------------------------------------------------------- */

static const char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* Encode `len` bytes from `in` into `out`. Returns the number of
 * output chars written (NOT including a trailing NUL). The caller
 * must size `out` to at least 4 * ((len + 2) / 3) + padding bytes.
 *
 * `pad` controls whether the output is padded with '=' to a 4-byte
 * boundary (true = OpenSSH .pub format, false = SHA256 fingerprint
 * format which strips '=' per OpenSSH convention).
 */
static size_t b64_encode(const uint8_t *in, size_t len, char *out, bool pad)
{
    size_t oi = 0;
    size_t i  = 0;
    while (i + 3u <= len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8)
                     | (uint32_t)in[i + 2];
        out[oi++] = kBase64Alphabet[(v >> 18) & 0x3Fu];
        out[oi++] = kBase64Alphabet[(v >> 12) & 0x3Fu];
        out[oi++] = kBase64Alphabet[(v >> 6) & 0x3Fu];
        out[oi++] = kBase64Alphabet[v & 0x3Fu];
        i += 3u;
    }
    size_t tail = len - i;
    if (tail == 1u) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[oi++] = kBase64Alphabet[(v >> 18) & 0x3Fu];
        out[oi++] = kBase64Alphabet[(v >> 12) & 0x3Fu];
        if (pad) { out[oi++] = '='; out[oi++] = '='; }
    } else if (tail == 2u) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[oi++] = kBase64Alphabet[(v >> 18) & 0x3Fu];
        out[oi++] = kBase64Alphabet[(v >> 12) & 0x3Fu];
        out[oi++] = kBase64Alphabet[(v >> 6) & 0x3Fu];
        if (pad) { out[oi++] = '='; }
    }
    return oi;
}

/* ---------------------------------------------------------------- */
/* RFC 4253 "ssh-ed25519" blob construction                          */
/* ---------------------------------------------------------------- */

/*
 * Pack the public key into the RFC 4253 ssh-ed25519 wire format:
 *
 *   uint32 BE length=11; "ssh-ed25519"
 *   uint32 BE length=32; <32 bytes pubkey>
 *
 * Total = 4 + 11 + 4 + 32 = 51 bytes.
 */
#define HOSTKEY_RFC4253_BLOB_LEN  51u

static void pack_rfc4253(const uint8_t pub[HOST_KEY_PUB_LEN],
                         uint8_t out[HOSTKEY_RFC4253_BLOB_LEN])
{
    static const char prefix[] = "ssh-ed25519";
    size_t plen = sizeof(prefix) - 1u;   /* 11 */
    size_t pos  = 0;
    out[pos++] = 0; out[pos++] = 0; out[pos++] = 0; out[pos++] = (uint8_t)plen;
    memcpy(out + pos, prefix, plen);
    pos += plen;
    out[pos++] = 0; out[pos++] = 0; out[pos++] = 0; out[pos++] = (uint8_t)HOST_KEY_PUB_LEN;
    memcpy(out + pos, pub, HOST_KEY_PUB_LEN);
}

/* ---------------------------------------------------------------- */
/* VFS helpers                                                       */
/* ---------------------------------------------------------------- */

static struct lfs_mount *resolve_mount(void)
{
    const char *subpath = NULL;
    return (struct lfs_mount *)vfs_get_mount_ctx(HOSTKEY_MNT_PREFIX, &subpath);
}

static int ensure_dirs(struct lfs_mount *mnt)
{
    /* Create /etc and /etc/ssh. LFS_ERR_EXIST means the dir is
     * already there and we proceed; any other negative return is a
     * real failure (NOMEM / IO / NOSPC) that the caller needs to see
     * so it can return HOST_KEY_E_PERSIST with a meaningful cause
     * rather than letting `write_atomic` blow up later. */
    int rc = littlefs_mkdir(mnt, HOSTKEY_DIR_LFS);
    if (rc != 0 && rc != LFS_ERR_EXIST) return rc;
    rc = littlefs_mkdir(mnt, HOSTKEY_SUBDIR_LFS);
    if (rc != 0 && rc != LFS_ERR_EXIST) return rc;
    return 0;
}

#define READ_WRONG_SIZE  1

#if defined(ENABLE_BOOT_TESTS)
static int (*g_read_result_hook)(int n);

void host_key_test_set_read_result_hook(int (*fn)(int n))
{
    g_read_result_hook = fn;
}
#endif

/* 0: `want` bytes read. LFS_ERR_NOENT: no such file, the only result that
 * means "no key yet" (#1609). Any other negative value: the file is there but
 * could not be read. READ_WRONG_SIZE: it does not hold exactly `want` bytes.
 *
 * "Wrong size" comes from the size query alone, and only when that query
 * succeeded: such a file reads the same next time, so the caller does not
 * retry it (#1719), and it is not read at all. Everything that goes wrong
 * with a file of the right size is a read failure, which a later attempt
 * may not see: a failed size query, a failed read, and a read that returns
 * fewer bytes than the size the file has. */
static int read_full(struct lfs_mount *mnt, const char *path,
                     uint8_t *buf, size_t want)
{
    int fd = littlefs_file_open(mnt, path, LFS_O_RDONLY);
    if (fd < 0) return fd;
    int rc;
    const int size = littlefs_file_size(mnt, fd);
    if (size < 0) {
        rc = (size == LFS_ERR_NOENT) ? LFS_ERR_IO : size;
    } else if ((size_t)size != want) {
        rc = READ_WRONG_SIZE;
    } else {
        int n = littlefs_file_read(mnt, fd, buf, want);
#if defined(ENABLE_BOOT_TESTS)
        if (g_read_result_hook != NULL) {
            n = g_read_result_hook(n);
        }
#endif
        if (n < 0) {
            rc = (n == LFS_ERR_NOENT) ? LFS_ERR_IO : n;
        } else {
            rc = ((size_t)n == want) ? 0 : LFS_ERR_IO;     /* short read */
        }
    }
    (void)littlefs_file_close(mnt, fd);     /* read only: nothing to write */
    return rc;
}

static int write_atomic(struct lfs_mount *mnt,
                        const char *final_path, const char *tmp_path,
                        const uint8_t *buf, size_t len)
{
    int fd = littlefs_file_open(mnt, tmp_path,
                                LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (fd < 0) return -1;
    int n = littlefs_file_write(mnt, fd, buf, len);
    int synced = littlefs_file_sync(mnt, fd);
    int closed = littlefs_file_close(mnt, fd);
    /* The rename must not happen after a failed sync or close: the .tmp file
     * is empty then, and it would replace the key (#1579). A close after a
     * failed sync returns 0, so both count. */
    if (n != (int)len || synced < 0 || closed < 0) {
        (void)littlefs_remove(mnt, tmp_path);
        return -1;
    }
    /* No remove before the rename: lfs_rename replaces an existing
     * destination in a single commit (pinned by
     * test_rename_replaces_existing_destination), while removing
     * first left a power-loss window with no host key on disk and a
     * new key, i.e. a changed fingerprint, on next boot (#1067). */
    if (littlefs_rename(mnt, tmp_path, final_path) != 0) {
        (void)littlefs_remove(mnt, tmp_path);
        return -1;
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* Generation                                                        */
/* ---------------------------------------------------------------- */

/*
 * Generate a fresh keypair and pack it into the 64-byte SLM-OS
 * persistence layout: 32-byte seed (private) || 32-byte pub.
 *
 * wolfSSL's `wc_ed25519_export_key` returns a 64-byte private side
 * (the seed CONCATENATED with the public key — RFC 8032 §5.1.5
 * "expanded private key"). We don't want that layout on disk —
 * OpenSSH and every other tool stores the 32-byte seed alone — so
 * we use `wc_ed25519_export_private_only` + `wc_ed25519_export_public`
 * to get the two halves explicitly.
 */
static int generate_keypair(uint8_t out[HOST_KEY_RAW_BUF_LEN])
{
    WC_RNG      rng;
    ed25519_key key;

    int rc = wc_InitRng(&rng);
    if (rc != 0) return -1;
    rc = wc_ed25519_init(&key);
    if (rc != 0) { wc_FreeRng(&rng); return -1; }

    rc = wc_ed25519_make_key(&rng, ED25519_KEY_SIZE, &key);
    if (rc != 0) goto out;

    uint32_t plen = HOST_KEY_PRIV_LEN;
    rc = wc_ed25519_export_private_only(&key, out, &plen);
    if (rc != 0 || plen != HOST_KEY_PRIV_LEN) { rc = -1; goto out; }

    uint32_t ulen = HOST_KEY_PUB_LEN;
    rc = wc_ed25519_export_public(&key, out + HOST_KEY_PRIV_LEN, &ulen);
    if (rc != 0 || ulen != HOST_KEY_PUB_LEN) { rc = -1; goto out; }

    rc = 0;
out:
    wc_ed25519_free(&key);
    wc_FreeRng(&rng);
    return rc;
}

/*
 * Every new key goes through here (#1648): on a jitter-only boot the
 * DRBG that wc_ed25519_make_key draws from is seeded from timer samples
 * alone, so no key is made. rng_require_seeded_boot prints the [RNG]
 * refusal line naming the missing seed sources. Returns HOST_KEY_OK,
 * HOST_KEY_E_ENTROPY or HOST_KEY_E_GENERATE.
 */
#if defined(ENABLE_BOOT_TESTS)
static void (*g_after_generate_hook)(void);

void host_key_test_set_after_generate_hook(void (*fn)(void))
{
    g_after_generate_hook = fn;
}
#endif

static int new_keypair(uint8_t out[HOST_KEY_RAW_BUF_LEN])
{
    if (!rng_require_seeded_boot("host-key generation")) {
        secure_zero(out, HOST_KEY_RAW_BUF_LEN);
        return HOST_KEY_E_ENTROPY;
    }
    if (generate_keypair(out) != 0) {
        return HOST_KEY_E_GENERATE;
    }
#if defined(ENABLE_BOOT_TESTS)
    if (g_after_generate_hook != NULL) {
        g_after_generate_hook();
    }
#endif
    /* Check again before the key is used or saved: a TRNG read failure
     * during wc_ed25519_make_key demotes the class (rng_get_bytes then
     * served those bytes from the jitter pool), and a key drawn from
     * that must not be persisted. Every caller persists or uses the
     * key straight after this returns. */
    if (!rng_require_seeded_boot("host-key persist")) {
        secure_zero(out, HOST_KEY_RAW_BUF_LEN);
        return HOST_KEY_E_ENTROPY;
    }
    return HOST_KEY_OK;
}

/* ---------------------------------------------------------------- */
/* Public-key file formatting                                        */
/* ---------------------------------------------------------------- */

/*
 * Build the .pub line "ssh-ed25519 <base64> SLM-OS\n".
 * Returns the byte length (no NUL).
 */
static size_t format_pub_line(const uint8_t pub[HOST_KEY_PUB_LEN],
                              char *out, size_t cap)
{
    static const char k_prefix[]  = "ssh-ed25519 ";
    static const char k_comment[] = " SLM-OS\n";

    size_t pos = 0;
    for (size_t i = 0; i < sizeof(k_prefix) - 1u; i++) {
        if (pos >= cap) return 0;
        out[pos++] = k_prefix[i];
    }

    uint8_t blob[HOSTKEY_RFC4253_BLOB_LEN];
    pack_rfc4253(pub, blob);

    /* Worst-case base64 length: 4 * ((51 + 2) / 3) = 72 chars + 3 pad. */
    char b64[80];
    size_t b64len = b64_encode(blob, sizeof(blob), b64, /* pad */ true);
    if (pos + b64len > cap) return 0;
    memcpy(out + pos, b64, b64len);
    pos += b64len;

    for (size_t i = 0; i < sizeof(k_comment) - 1u; i++) {
        if (pos >= cap) return 0;
        out[pos++] = k_comment[i];
    }
    return pos;
}

/* ---------------------------------------------------------------- */
/* Public API                                                        */
/* ---------------------------------------------------------------- */

static int persist_pair(struct lfs_mount *mnt,
                        const uint8_t priv_pub[HOST_KEY_RAW_BUF_LEN])
{
    if (ensure_dirs(mnt) != 0) return HOST_KEY_E_PERSIST;

    /* Private key first (the load-time check looks for this). */
    if (write_atomic(mnt, hk_file(), hk_tmp(),
                     priv_pub, HOST_KEY_RAW_BUF_LEN) != 0) {
        return HOST_KEY_E_PERSIST;
    }

    /* .pub line. */
    char pub_line[160];
    size_t pub_len = format_pub_line(priv_pub + HOST_KEY_PRIV_LEN,
                                      pub_line, sizeof(pub_line));
    if (pub_len == 0u ||
        write_atomic(mnt, hk_pub(), hk_pub_tmp(),
                     (const uint8_t *)pub_line, pub_len) != 0) {
        /* The key itself is saved. An older .pub belongs to another key. */
        (void)littlefs_remove(mnt, hk_pub());
        return HOST_KEY_E_PUB_FILE;
    }
    return HOST_KEY_OK;
}

int host_key_load_or_generate(uint8_t priv_pub_out[HOST_KEY_RAW_BUF_LEN])
{
    if (!priv_pub_out) return HOST_KEY_E_BAD_ARG;

    struct lfs_mount *mnt = resolve_mount();
    if (!mnt) {
        /* No /mnt/files. Fall back to ephemeral (in-memory) key —
         * the caller (sshd_start) gets a valid keypair but it won't
         * survive a reboot. Returning OK here is the contract: a
         * boot without a persistent FS still gets a working sshd. */
        int gen = new_keypair(priv_pub_out);
        if (gen != HOST_KEY_OK) return gen;
        uart_printf("[SSHD] host key: ephemeral (no /mnt/files mount)\r\n");
        return HOST_KEY_OK;
    }

    int rd = read_full(mnt, hk_file(), priv_pub_out, HOST_KEY_RAW_BUF_LEN);
    if (rd == 0) {
        uart_printf("[SSHD] host key: loaded from %s%s\r\n",
                    HOSTKEY_MNT_PREFIX, hk_file());
        return HOST_KEY_OK;
    }
    if (rd != LFS_ERR_NOENT) {
        /* The key is there but could not be read (or is not 64 bytes). A new
         * key would replace it and change the server's fingerprint (#1609):
         * refuse instead, and leave the decision to the operator. */
        secure_zero(priv_pub_out, HOST_KEY_RAW_BUF_LEN);
        if (rd == READ_WRONG_SIZE) {
            uart_printf("[SSHD] host key: %s%s is not %u bytes; not replacing it "
                        "(`sshd regenerate-host-key` makes a new key)\r\n",
                        HOSTKEY_MNT_PREFIX, hk_file(),
                        (unsigned)HOST_KEY_RAW_BUF_LEN);
            /* Its own code: the size query worked and gave another size
             * (the bytes are not read), so asking again changes nothing
             * and the caller must not retry (#1719). */
            return HOST_KEY_E_DAMAGED;
        } else {
            uart_printf("[SSHD] host key: cannot read %s%s (%d); not replacing it "
                        "(`sshd regenerate-host-key` makes a new key)\r\n",
                        HOSTKEY_MNT_PREFIX, hk_file(), rd);
        }
        return HOST_KEY_E_LOAD;
    }

    /* Not present — first boot. Generate + persist. */
    int rc = new_keypair(priv_pub_out);
    if (rc != HOST_KEY_OK) return rc;
    rc = persist_pair(mnt, priv_pub_out);
    if (rc == HOST_KEY_OK) {
        uart_printf("[SSHD] host key: generated + persisted to %s%s\r\n",
                    HOSTKEY_MNT_PREFIX, hk_file());
    } else if (rc == HOST_KEY_E_PUB_FILE) {
        uart_printf("[SSHD] host key: generated + persisted, but its .pub file "
                    "could not be written\r\n");
        rc = HOST_KEY_OK;
    } else {
        uart_printf("[SSHD] host key: persist failed (%d) — using ephemeral\r\n", rc);
        /* Don't fail the boot; the in-memory key is still usable. */
        rc = HOST_KEY_OK;
    }
    return rc;
}

int host_key_regenerate(uint8_t priv_pub_out[HOST_KEY_RAW_BUF_LEN])
{
    if (!priv_pub_out) return HOST_KEY_E_BAD_ARG;

    struct lfs_mount *mnt = resolve_mount();
    if (!mnt) {
        return host_key_load_or_generate(priv_pub_out);
    }
    /* The old key is replaced only by a saved new one, so a failed write leaves
     * it in place (#1579). */
    int gen = new_keypair(priv_pub_out);
    if (gen != HOST_KEY_OK) return gen;
    return persist_pair(mnt, priv_pub_out);
}

int host_key_fingerprint(const uint8_t pub[HOST_KEY_PUB_LEN],
                         char *out, size_t cap)
{
    if (!pub || !out || cap < HOST_KEY_FINGERPRINT_MAX) return HOST_KEY_E_BAD_ARG;

    uint8_t blob[HOSTKEY_RFC4253_BLOB_LEN];
    pack_rfc4253(pub, blob);

    uint8_t digest[SHA256_DIGEST_LEN];
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, blob, sizeof(blob));
    sha256_final(&ctx, digest);

    /* "SHA256:" prefix + base64-without-padding of the 32-byte digest. */
    static const char k_pfx[] = "SHA256:";
    size_t pos = 0;
    for (size_t i = 0; i < sizeof(k_pfx) - 1u && pos < cap - 1u; i++) {
        out[pos++] = k_pfx[i];
    }
    pos += b64_encode(digest, sizeof(digest), out + pos, /* pad */ false);
    if (pos >= cap) return HOST_KEY_E_BAD_ARG;
    out[pos] = '\0';
    return HOST_KEY_OK;
}
