/*
 * test_host_key.c — Ed25519 host-key persistence coverage.
 *
 * Verifies the read/generate/persist contract documented in
 * `kernel/net/ssh/host_key.h`:
 *
 *   - First call generates + persists; subsequent calls return the
 *     same bytes (read path).
 *   - Fingerprint is stable for the same public key and deterministic
 *     across calls.
 *   - Different public keys produce different fingerprints.
 *
 * The "persist across reboots" claim is verifiable on hardware (#199e)
 * but inside a QEMU test run we can only check that two same-boot
 * calls return identical bytes — the littlefs mount is reused between
 * them, which is the same code path as a fresh load post-reboot.
 *
 * Gated on NET_SSHD so the test only compiles when the daemon is
 * enabled (the host_key module is only built then). #199b / #892.
 */

#if defined(NET_SSHD)

#include "host_key.h"
#include "littlefs_slm.h"
#include "lfs.h"
#include "rng.h"
#include "unity.h"
#include "vfs.h"

#include <stdbool.h>

#include <stdint.h>
#include <string.h>

static void test_load_or_generate_produces_keypair(void)
{
    uint8_t buf[HOST_KEY_RAW_BUF_LEN];
    memset(buf, 0, sizeof(buf));

    int rc = host_key_load_or_generate(buf);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, rc);

    /* Private + public should both be non-zero with overwhelming
     * probability for a real Ed25519 keypair. */
    int priv_nz = 0, pub_nz = 0;
    for (size_t i = 0; i < HOST_KEY_PRIV_LEN; i++) {
        if (buf[i] != 0u) { priv_nz = 1; break; }
    }
    for (size_t i = 0; i < HOST_KEY_PUB_LEN; i++) {
        if (buf[HOST_KEY_PRIV_LEN + i] != 0u) { pub_nz = 1; break; }
    }
    TEST_ASSERT_EQUAL_INT(1, priv_nz);
    TEST_ASSERT_EQUAL_INT(1, pub_nz);
}

static void test_load_after_generate_matches(void)
{
    uint8_t a[HOST_KEY_RAW_BUF_LEN];
    uint8_t b[HOST_KEY_RAW_BUF_LEN];
    memset(a, 0, sizeof(a));
    memset(b, 0, sizeof(b));

    /* First call generates + persists (or loads if a prior test
     * already did). */
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(a));
    /* Second call exercises the load path — bytes must match. */
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(b));
    TEST_ASSERT_EQUAL_MEMORY(a, b, HOST_KEY_RAW_BUF_LEN);
}

static void test_fingerprint_is_stable(void)
{
    uint8_t buf[HOST_KEY_RAW_BUF_LEN];
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(buf));

    char fp_a[HOST_KEY_FINGERPRINT_MAX];
    char fp_b[HOST_KEY_FINGERPRINT_MAX];
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK,
        host_key_fingerprint(buf + HOST_KEY_PRIV_LEN, fp_a, sizeof(fp_a)));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK,
        host_key_fingerprint(buf + HOST_KEY_PRIV_LEN, fp_b, sizeof(fp_b)));
    TEST_ASSERT_EQUAL_STRING(fp_a, fp_b);

    /* Must start with the OpenSSH "SHA256:" prefix. */
    TEST_ASSERT_EQUAL_INT(0, strncmp(fp_a, "SHA256:", 7));
    /* "SHA256:" + 43 base64 chars (no padding) = 50 chars. */
    TEST_ASSERT_EQUAL_INT(50, (int)strlen(fp_a));
}

static void test_fingerprint_differs_for_different_keys(void)
{
    /* Build two synthetic public keys with all-A vs all-B bytes —
     * SHA-256 of their RFC 4253 blobs must differ. */
    uint8_t pub_a[HOST_KEY_PUB_LEN];
    uint8_t pub_b[HOST_KEY_PUB_LEN];
    memset(pub_a, 0xAAu, sizeof(pub_a));
    memset(pub_b, 0xBBu, sizeof(pub_b));

    char fp_a[HOST_KEY_FINGERPRINT_MAX];
    char fp_b[HOST_KEY_FINGERPRINT_MAX];
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK,
        host_key_fingerprint(pub_a, fp_a, sizeof(fp_a)));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK,
        host_key_fingerprint(pub_b, fp_b, sizeof(fp_b)));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(fp_a, fp_b));
}

static void test_regenerate_produces_new_key(void)
{
    uint8_t before[HOST_KEY_RAW_BUF_LEN];
    uint8_t after[HOST_KEY_RAW_BUF_LEN];

    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(before));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_regenerate(after));

    /* Equal bytes after regenerate would imply the regenerate code
     * path read the file rather than removing + recreating. */
    int differ = (memcmp(before, after, HOST_KEY_RAW_BUF_LEN) != 0);
    TEST_ASSERT_EQUAL_INT(1, differ);
}

static void test_fingerprint_buf_too_small(void)
{
    uint8_t pub[HOST_KEY_PUB_LEN];
    memset(pub, 0x55u, sizeof(pub));
    char tiny[8];
    int rc = host_key_fingerprint(pub, tiny, sizeof(tiny));
    TEST_ASSERT_NOT_EQUAL(0, rc);
}

/* ---- Jitter-only boots (#1648) ----
 *
 * rng_test_force_jitter_only makes this boot look jitter-only. The key
 * file is saved first and put back after, so the tests above and the
 * suites after this one see the key they had. */

#define HK_FILE "/etc/ssh/host_ed25519_key"

static struct lfs_mount *hk_mount(void)
{
    const char *sub;
    struct lfs_mount *m = vfs_get_mount_ctx("/mnt/files", &sub);
    if (!m) {
        unity_fail(__FILE__, __LINE__, "/mnt/files is not mounted");
    }
    return m;
}

/* Bytes read, or -1 when the file can't be opened. */
static int hk_read(struct lfs_mount *m, uint8_t *buf, size_t cap)
{
    int f = littlefs_file_open(m, HK_FILE, LFS_O_RDONLY);
    if (f < 0) return -1;
    int n = littlefs_file_read(m, f, buf, cap);
    (void)littlefs_file_close(m, f);
    return n;
}

static void hk_write(struct lfs_mount *m, const uint8_t *buf, size_t len)
{
    (void)littlefs_mkdir(m, "/etc");
    (void)littlefs_mkdir(m, "/etc/ssh");
    int f = littlefs_file_open(m, HK_FILE, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    TEST_ASSERT_TRUE(f >= 0);
    TEST_ASSERT_EQUAL_INT((int)len, littlefs_file_write(m, f, buf, len));
    TEST_ASSERT_EQUAL_INT(0, littlefs_file_close(m, f));
}

struct hk_saved {
    uint8_t key[HOST_KEY_RAW_BUF_LEN];
    bool    had;
};

static void hk_save(struct lfs_mount *m, struct hk_saved *s)
{
    s->had = (hk_read(m, s->key, sizeof(s->key)) == (int)sizeof(s->key));
}

static void hk_restore(struct lfs_mount *m, const struct hk_saved *s)
{
    (void)rng_test_force_jitter_only(false);
    if (s->had) {
        hk_write(m, s->key, sizeof(s->key));
    } else {
        (void)littlefs_remove(m, HK_FILE);
    }
}

/* No key on disk and a jitter-only boot: nothing is generated or written,
 * and the result is HOST_KEY_E_ENTROPY, never HOST_KEY_E_LOAD (a failed
 * read; #1719 retries only that). */
static void test_jitter_only_refuses_generation(void)
{
    struct lfs_mount *m = hk_mount();
    if (!m) return;
    struct hk_saved saved;
    hk_save(m, &saved);
    (void)littlefs_remove(m, HK_FILE);

    uint8_t buf[HOST_KEY_RAW_BUF_LEN];
    uint8_t zero[HOST_KEY_RAW_BUF_LEN];
    memset(buf, 0xA5, sizeof(buf));
    memset(zero, 0, sizeof(zero));
    (void)rng_test_force_jitter_only(true);
    int rc = host_key_load_or_generate(buf);
    (void)rng_test_force_jitter_only(false);
    uint8_t probe[HOST_KEY_RAW_BUF_LEN];
    int on_disk = hk_read(m, probe, sizeof(probe));
    hk_restore(m, &saved);

    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_ENTROPY, rc);
    TEST_ASSERT_NOT_EQUAL(HOST_KEY_E_LOAD, rc);
    TEST_ASSERT_EQUAL_INT(-1, on_disk);
    TEST_ASSERT_EQUAL_MEMORY(zero, buf, sizeof(buf));
}

/* A class demoted between the generation gate and the save (a TRNG read
 * failure inside wc_ed25519_make_key) means the new key is thrown away:
 * HOST_KEY_E_ENTROPY, buffer zeroed, nothing on disk. */
static void hk_demote_after_generate(void)
{
    (void)rng_test_force_jitter_only(true);
}

static void test_demoted_during_generation_persists_nothing(void)
{
    struct lfs_mount *m = hk_mount();
    if (!m) return;
    struct hk_saved saved;
    hk_save(m, &saved);
    (void)littlefs_remove(m, HK_FILE);

    uint8_t buf[HOST_KEY_RAW_BUF_LEN];
    uint8_t zero[HOST_KEY_RAW_BUF_LEN];
    memset(buf, 0xA5, sizeof(buf));
    memset(zero, 0, sizeof(zero));
    (void)rng_test_force_jitter_only(false);
    const bool seeded = rng_boot_entropy_ok();
    host_key_test_set_after_generate_hook(hk_demote_after_generate);
    int rc = host_key_load_or_generate(buf);
    host_key_test_set_after_generate_hook(NULL);
    (void)rng_test_force_jitter_only(false);
    uint8_t probe[HOST_KEY_RAW_BUF_LEN];
    int on_disk = hk_read(m, probe, sizeof(probe));
    hk_restore(m, &saved);

    /* Needs a seeded boot to get past the first gate at all. */
    TEST_ASSERT_TRUE_MESSAGE(seeded, "boot is not seeded; the first gate refuses");
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_ENTROPY, rc);
    TEST_ASSERT_EQUAL_INT(-1, on_disk);
    TEST_ASSERT_EQUAL_MEMORY(zero, buf, sizeof(buf));
}

/* An existing key loads on a jitter-only boot (no random bytes needed),
 * but `sshd regenerate-host-key` is refused and leaves it in place. */
static void test_jitter_only_loads_but_refuses_regenerate(void)
{
    struct lfs_mount *m = hk_mount();
    if (!m) return;
    struct hk_saved saved;
    hk_save(m, &saved);
    uint8_t known[HOST_KEY_RAW_BUF_LEN];
    for (size_t i = 0; i < sizeof(known); i++) {
        known[i] = (uint8_t)(0x30u + i);
    }
    hk_write(m, known, sizeof(known));

    uint8_t loaded[HOST_KEY_RAW_BUF_LEN];
    uint8_t regen[HOST_KEY_RAW_BUF_LEN];
    memset(loaded, 0, sizeof(loaded));
    (void)rng_test_force_jitter_only(true);
    int rc_load = host_key_load_or_generate(loaded);
    int rc_regen = host_key_regenerate(regen);
    (void)rng_test_force_jitter_only(false);
    uint8_t now[HOST_KEY_RAW_BUF_LEN];
    int n = hk_read(m, now, sizeof(now));
    hk_restore(m, &saved);

    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, rc_load);
    TEST_ASSERT_EQUAL_MEMORY(known, loaded, sizeof(known));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_ENTROPY, rc_regen);
    TEST_ASSERT_EQUAL_INT((int)sizeof(now), n);
    TEST_ASSERT_EQUAL_MEMORY(known, now, sizeof(known));
}

int test_suite_host_key(void)
{
    UnityBegin("SSH host key (Ed25519, VFS-persisted)");

    RUN_TEST(test_load_or_generate_produces_keypair);
    RUN_TEST(test_load_after_generate_matches);
    RUN_TEST(test_fingerprint_is_stable);
    RUN_TEST(test_fingerprint_differs_for_different_keys);
    RUN_TEST(test_regenerate_produces_new_key);
    RUN_TEST(test_fingerprint_buf_too_small);
    RUN_TEST(test_jitter_only_refuses_generation);
    RUN_TEST(test_demoted_during_generation_persists_nothing);
    RUN_TEST(test_jitter_only_loads_but_refuses_regenerate);

    return UnityEnd();
}

#else  /* !NET_SSHD */

/* Keep the TU non-empty so -Wpedantic stays happy when NET_SSHD is
 * off. The test_suite_host_key() symbol is only referenced from
 * test_harness.c inside an #if defined(NET_SSHD) guard, so this
 * stub never runs in the OFF build. */
typedef int test_host_key_placeholder_t;

#endif /* NET_SSHD */
