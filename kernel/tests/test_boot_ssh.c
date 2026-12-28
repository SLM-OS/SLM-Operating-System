/*
 * test_boot_ssh.c - SSH host key and user file from the boot partition
 *                   (#1400, boot_ssh.h).
 *
 * Three layers, each with the cases a damaged boot partition can produce:
 *
 *   envelope   boot_ssh_envelope_check(): good files; every truncation;
 *              one byte more; every single-bit flip; the other kind; a
 *              payload length the kind does not allow; the size bounds.
 *              One golden file made by scripts/slmos-ssh-state.py pins the
 *              format the host tool and the kernel share.
 *   record     boot_ssh_take(): every status the stub can leave, a length
 *              larger than the array, a caller buffer that is too small;
 *              the record's bytes are zeroed whatever the outcome.
 *   stub       efi_ssh_load() against a fake firmware: both files from the
 *              volume the image was loaded from, no directory, one file
 *              missing, a read error, a file one byte over its bound,
 *              short reads; every failure status at each of the four
 *              steps that find the boot volume and its directory; and
 *              that no other volume is opened, whatever it holds, and
 *              the firmware is never asked for a list of volumes.
 *   stores     (NET_SSHD) host_key.c and passwd.c on a boot with a record:
 *              the key and the users are used, nothing is written to
 *              /mnt/files, a missing key gives one key for the whole boot
 *              and says so, a refused file is neither replaced nor used
 *              in part, and run-time changes work and are marked as
 *              lasting until the reboot.
 *
 * Under QEMU the test kernel boots without the EFI stub and the live
 * record is BOOT_SSH_NOT_UEFI. A NET_SSHD test kernel booted UEFI-direct
 * on a Jetson has a record from the stub: test_harness_init() sets it
 * aside (test_boot_ssh_detach_live_record) before any suite runs, so the
 * sshd suites keep using /mnt/files there as under QEMU, and that boot's
 * shell does too. The suite saves the live record, drives its own, and
 * restores it.
 */

#include "boot_source.h"
#include "boot_ssh.h"
#include "efi.h"
#include "sha256.h"
#include "unity.h"
#include "wipe_witness.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* RFC 8032 section 7.1, test 1: a seed and its public key. */
static const uint8_t k_seed[32] = {
    0x9d, 0x61, 0xb1, 0x9d, 0xef, 0xfd, 0x5a, 0x60, 0xba, 0x84, 0x4a, 0xf4,
    0x92, 0xec, 0x2c, 0xc4, 0x44, 0x49, 0xc5, 0x69, 0x7b, 0x32, 0x69, 0x19,
    0x70, 0x3b, 0xac, 0x03, 0x1c, 0xae, 0x7f, 0x60,
};
static const uint8_t k_pub[32] = {
    0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7, 0xd5, 0x4b, 0xfe, 0xd3,
    0xc9, 0x64, 0x07, 0x3a, 0x0e, 0xe1, 0x72, 0xf3, 0xda, 0xa6, 0x23, 0x25,
    0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51, 0x1a,
};
/* What scripts/slmos-ssh-state.py puts at bytes 16..47 of the host key
 * file for that pair (scripts/tests/test-slmos-ssh-state.sh checks the
 * same value from the tool's side). */
static const uint8_t k_golden_sum[32] = {
    0xe8, 0xba, 0x0d, 0xaa, 0x52, 0xa2, 0xcd, 0xba, 0x72, 0x46, 0x3f, 0x67,
    0xb9, 0x85, 0xb9, 0x78, 0x78, 0x06, 0x3c, 0xa1, 0x24, 0x7f, 0x26, 0xf4,
    0x9f, 0x1c, 0x81, 0x95, 0x89, 0x36, 0xa4, 0x50,
};
#define GOLDEN_FINGERPRINT "SHA256:bbXpuKG6zhzdmnxq256TlqzFBzRl2f6OOg722cYNbU8"

/* A line the host tool made (salt 00..0f, N=2^4 so the check is quick
 * under TCG) for the password below. */
#define GOLDEN_USER     "tester"
#define GOLDEN_PASSWORD "golden-pw"
#define GOLDEN_LINE \
    "tester:$scrypt$N=4,r=8,p=1$AAECAwQFBgcICQoLDA0ODw$" \
    "ZLW1hQzWlFXgL+rP77Ye2f2vXvQ0igfD9NciQU65FSw:0:/\n"

/* ------------------------------------------------------------------ */
/* Building files                                                      */
/* ------------------------------------------------------------------ */

static uint8_t g_file[BOOT_SSH_PASSWD_FILE_MAX + 64u];
static uint8_t g_file2[BOOT_SSH_PASSWD_FILE_MAX + 64u];

/* Envelope around `payload`, with a correct checksum whatever the kind
 * and length (so a test can make a well-formed file of a wrong shape). */
static size_t make_file(uint8_t *out, uint32_t kind, const void *payload,
                        size_t n)
{
    memcpy(out, BOOT_SSH_MAGIC, BOOT_SSH_MAGIC_LEN);
    out[8] = (uint8_t)kind;
    out[9] = out[10] = out[11] = 0;
    out[12] = (uint8_t)n;
    out[13] = (uint8_t)(n >> 8);
    out[14] = (uint8_t)(n >> 16);
    out[15] = (uint8_t)(n >> 24);
    memcpy(out + BOOT_SSH_HDR_LEN, payload, n);
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, out, 16);
    sha256_update(&ctx, out + BOOT_SSH_HDR_LEN, n);
    sha256_final(&ctx, out + 16);
    return BOOT_SSH_HDR_LEN + n;
}

static size_t make_key_file(uint8_t *out)
{
    uint8_t pair[64];
    memcpy(pair, k_seed, 32);
    memcpy(pair + 32, k_pub, 32);
    return make_file(out, BOOT_SSH_KIND_HOST_KEY, pair, sizeof(pair));
}

static size_t make_passwd_file(uint8_t *out, const char *text)
{
    return make_file(out, BOOT_SSH_KIND_PASSWD, text, strlen(text));
}

static enum boot_ssh_verdict check(const uint8_t *f, size_t n, uint32_t kind)
{
    const uint8_t *p = NULL;
    size_t plen = 0;
    enum boot_ssh_verdict v = boot_ssh_envelope_check(f, n, kind, &p, &plen);
    if (v != BOOT_SSH_V_OK) {
        /* A refused file hands out nothing. */
        if (p != NULL || plen != 0u) {
            return BOOT_SSH_V_OK;       /* makes the caller's assert fail */
        }
    }
    return v;
}

/* ------------------------------------------------------------------ */
/* Envelope                                                            */
/* ------------------------------------------------------------------ */

static void test_envelope_accepts_good_files(void)
{
    const uint8_t *p = NULL;
    size_t plen = 0;
    size_t n = make_key_file(g_file);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_KEY_FILE_MAX, n);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_OK,
        boot_ssh_envelope_check(g_file, n, BOOT_SSH_KIND_HOST_KEY, &p, &plen));
    TEST_ASSERT_TRUE(p == g_file + BOOT_SSH_HDR_LEN);
    TEST_ASSERT_EQUAL_UINT32(64, plen);
    TEST_ASSERT_EQUAL_INT(0, memcmp(p, k_seed, 32));

    n = make_passwd_file(g_file, GOLDEN_LINE);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_OK,
        boot_ssh_envelope_check(g_file, n, BOOT_SSH_KIND_PASSWD, &p, &plen));
    TEST_ASSERT_EQUAL_UINT32(strlen(GOLDEN_LINE), plen);
    TEST_ASSERT_EQUAL_INT(0, memcmp(p, GOLDEN_LINE, plen));
}

static void test_envelope_matches_the_host_tool(void)
{
    size_t n = make_key_file(g_file);
    TEST_ASSERT_EQUAL_UINT32(112, n);
    TEST_ASSERT_EQUAL_INT(0, memcmp(g_file, "SLMSSH1\0\1\0\0\0\100\0\0\0", 16));
    TEST_ASSERT_EQUAL_INT(0, memcmp(g_file + 16, k_golden_sum, 32));
}

static void test_envelope_refuses_every_truncation(void)
{
    size_t n = make_key_file(g_file);
    for (size_t cut = 0; cut < n; cut++) {
        enum boot_ssh_verdict v = check(g_file, cut, BOOT_SSH_KIND_HOST_KEY);
        TEST_ASSERT_TRUE(v == BOOT_SSH_V_SHORT || v == BOOT_SSH_V_LENGTH);
        TEST_ASSERT_EQUAL_INT(cut < BOOT_SSH_HDR_LEN ? BOOT_SSH_V_SHORT
                                                     : BOOT_SSH_V_LENGTH, v);
    }
    n = make_passwd_file(g_file, GOLDEN_LINE GOLDEN_LINE);
    for (size_t cut = 0; cut < n; cut++) {
        TEST_ASSERT_TRUE(check(g_file, cut, BOOT_SSH_KIND_PASSWD) != BOOT_SSH_V_OK);
    }
    /* Cut at a line boundary, the case only the length field can see. */
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_LENGTH,
        check(g_file, BOOT_SSH_HDR_LEN + strlen(GOLDEN_LINE), BOOT_SSH_KIND_PASSWD));
}

static void test_envelope_refuses_a_longer_file(void)
{
    size_t n = make_key_file(g_file);
    g_file[n] = 0;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_TOO_BIG,
                          check(g_file, n + 1u, BOOT_SSH_KIND_HOST_KEY));
    n = make_passwd_file(g_file, GOLDEN_LINE);
    g_file[n] = '\n';
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_LENGTH,
                          check(g_file, n + 1u, BOOT_SSH_KIND_PASSWD));
}

static void test_envelope_refuses_every_bit_flip(void)
{
    size_t n = make_key_file(g_file);
    for (size_t i = 0; i < n; i++) {
        for (unsigned bit = 0; bit < 8; bit++) {
            g_file[i] ^= (uint8_t)(1u << bit);
            TEST_ASSERT_TRUE(check(g_file, n, BOOT_SSH_KIND_HOST_KEY)
                             != BOOT_SSH_V_OK);
            g_file[i] ^= (uint8_t)(1u << bit);
        }
    }
    n = make_passwd_file(g_file, GOLDEN_LINE);
    for (size_t i = 0; i < n; i++) {
        g_file[i] ^= 0x10;
        TEST_ASSERT_TRUE(check(g_file, n, BOOT_SSH_KIND_PASSWD) != BOOT_SSH_V_OK);
        g_file[i] ^= 0x10;
    }
    /* A flipped payload byte is a checksum failure, by name. */
    g_file[n - 3u] ^= 1;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_CHECKSUM,
                          check(g_file, n, BOOT_SSH_KIND_PASSWD));
    g_file[0] ^= 1;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_MAGIC, check(g_file, n, BOOT_SSH_KIND_PASSWD));
}

static void test_envelope_refuses_the_other_kind(void)
{
    size_t n = make_key_file(g_file);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_KIND, check(g_file, n, BOOT_SSH_KIND_PASSWD));
    /* A user file of a host key file's size, read as a host key. (A
     * longer one is over the host key's size bound, which comes first.) */
    n = make_file(g_file, BOOT_SSH_KIND_PASSWD, GOLDEN_LINE,
                  BOOT_SSH_KEY_PAYLOAD_LEN);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_KIND, check(g_file, n, BOOT_SSH_KIND_HOST_KEY));
    n = make_passwd_file(g_file, GOLDEN_LINE);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_TOO_BIG,
                          check(g_file, n, BOOT_SSH_KIND_HOST_KEY));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_KIND, check(g_file, n, 3u));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_KIND,
                          check(NULL, n, BOOT_SSH_KIND_PASSWD));
}

static void test_envelope_bounds_the_payload(void)
{
    static char big[BOOT_SSH_PASSWD_PAYLOAD_MAX + 2u];
    memset(big, '#', sizeof(big));

    /* A well-formed host key file whose payload is 63 or 0 bytes. */
    size_t n = make_file(g_file, BOOT_SSH_KIND_HOST_KEY, big, 63);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_PAYLOAD_LEN,
                          check(g_file, n, BOOT_SSH_KIND_HOST_KEY));
    n = make_file(g_file, BOOT_SSH_KIND_HOST_KEY, big, 0);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_PAYLOAD_LEN,
                          check(g_file, n, BOOT_SSH_KIND_HOST_KEY));
    n = make_file(g_file, BOOT_SSH_KIND_HOST_KEY, big, 65);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_TOO_BIG,
                          check(g_file, n, BOOT_SSH_KIND_HOST_KEY));

    /* The user file: empty is refused, the bound is accepted, one more
     * byte is not, and a huge length field never reaches the hash. */
    n = make_file(g_file, BOOT_SSH_KIND_PASSWD, big, 0);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_PAYLOAD_LEN,
                          check(g_file, n, BOOT_SSH_KIND_PASSWD));
    n = make_file(g_file, BOOT_SSH_KIND_PASSWD, big, BOOT_SSH_PASSWD_PAYLOAD_MAX);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_PASSWD_FILE_MAX, n);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_OK, check(g_file, n, BOOT_SSH_KIND_PASSWD));
    n = make_file(g_file, BOOT_SSH_KIND_PASSWD, big,
                  BOOT_SSH_PASSWD_PAYLOAD_MAX + 1u);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_TOO_BIG,
                          check(g_file, n, BOOT_SSH_KIND_PASSWD));
    n = make_passwd_file(g_file, GOLDEN_LINE);
    g_file[12] = g_file[13] = g_file[14] = g_file[15] = 0xFF;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_LENGTH,
                          check(g_file, n, BOOT_SSH_KIND_PASSWD));
}

/* ------------------------------------------------------------------ */
/* Record                                                              */
/* ------------------------------------------------------------------ */

static struct boot_ssh_record g_rec;
static struct boot_ssh_record g_live;

/* What the stub left, before test_boot_ssh_detach_live_record(). */
static uint32_t g_boot_key_status = BOOT_SSH_NOT_UEFI;
static uint32_t g_boot_pw_status  = BOOT_SSH_NOT_UEFI;

/*
 * A test kernel does not use the boot partition's SSH files: wipe the
 * stub's record and mark it as a boot without one. Called once, from
 * test_harness_init(), before any suite and before the shell.
 */
void test_boot_ssh_detach_live_record(void)
{
    g_boot_key_status = slmos_boot_ssh.key.status;
    g_boot_pw_status  = slmos_boot_ssh.passwd.status;
    boot_ssh_wipe(&slmos_boot_ssh);
    slmos_boot_ssh.key.status    = BOOT_SSH_NOT_UEFI;
    slmos_boot_ssh.passwd.status = BOOT_SSH_NOT_UEFI;
    boot_ssh_latch_source();
}

static void rec_empty(struct boot_ssh_record *r)
{
    memset(r, 0, sizeof(*r));
    r->key.status = BOOT_SSH_ABSENT;
    r->passwd.status = BOOT_SSH_ABSENT;
}

static void rec_put(struct boot_ssh_record *r, uint32_t kind,
                    const uint8_t *file, size_t n)
{
    if (kind == BOOT_SSH_KIND_HOST_KEY) {
        memcpy(r->key_data, file, n);
        r->key.status = BOOT_SSH_READ;
        r->key.len = (uint32_t)n;
    } else {
        memcpy(r->passwd_data, file, n);
        r->passwd.status = BOOT_SSH_READ;
        r->passwd.len = (uint32_t)n;
    }
}

static bool all_zero(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] != 0) {
            return false;
        }
    }
    return true;
}

/* Review round 2, C4: the SHA-256 context that checked a file held the
 * last block hashed (the end of the private key, or of the last user's
 * hash). The check wipes it and the digest before either return; the
 * witness (wipe_witness.h) read both areas back as zero. The witness
 * exists in test kernels only; this file is also built into production
 * images, where the suite is never run. */
static void test_envelope_wipes_its_hash_context(void)
{
#if !defined(ENABLE_BOOT_TESTS)
    TEST_IGNORE_MESSAGE("no wipe witness outside a test kernel");
#else
    size_t n = make_key_file(g_file);
    uint32_t calls = wipe_witness_calls();
    uint32_t dirty = wipe_witness_dirty();

    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_OK, check(g_file, n, BOOT_SSH_KIND_HOST_KEY));
    TEST_ASSERT_EQUAL_UINT32(calls + 2u, wipe_witness_calls());

    /* A damaged file leaves by the other return, after the same wipes. */
    g_file[BOOT_SSH_HDR_LEN + 5u] ^= 0x10;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_CHECKSUM,
                          check(g_file, n, BOOT_SSH_KIND_HOST_KEY));
    TEST_ASSERT_EQUAL_UINT32(calls + 4u, wipe_witness_calls());

    /* The same for a user file. */
    n = make_passwd_file(g_file, GOLDEN_LINE);
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_OK, check(g_file, n, BOOT_SSH_KIND_PASSWD));
    TEST_ASSERT_EQUAL_UINT32(calls + 6u, wipe_witness_calls());

    /* A file refused before it is hashed has no context to wipe. */
    g_file[0] ^= 0x01;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_V_MAGIC, check(g_file, n, BOOT_SSH_KIND_PASSWD));
    TEST_ASSERT_EQUAL_UINT32(calls + 6u, wipe_witness_calls());

    /* Every area reported was zero when the witness read it. */
    TEST_ASSERT_EQUAL_UINT32(dirty, wipe_witness_dirty());
#endif
}

/* Review round 2, C3: boot_ssh_active() answers from a word latched once
 * (kernel_main, before any task exists), not from the record's status,
 * which boot_ssh_take() writes later under its caller's lock. */
static void test_active_is_latched_not_read_from_the_record(void)
{
    struct boot_ssh_record saved;
    memcpy(&saved, &slmos_boot_ssh, sizeof(saved));

    rec_empty(&slmos_boot_ssh);                     /* a boot with the stub */
    boot_ssh_latch_source();
    TEST_ASSERT_TRUE(boot_ssh_active());
    /* Every value a file's status takes later leaves the answer alone,
     * and so would a torn or damaged word. */
    static const uint32_t later[] = {
        BOOT_SSH_READ, BOOT_SSH_TAKEN, BOOT_SSH_REFUSED, BOOT_SSH_NOT_UEFI,
        0u, 0xFFFFFFFFu,
    };
    for (size_t i = 0; i < sizeof(later) / sizeof(later[0]); i++) {
        slmos_boot_ssh.key.status = later[i];
        slmos_boot_ssh.passwd.status = later[i];
        TEST_ASSERT_TRUE(boot_ssh_active());
    }

    slmos_boot_ssh.key.status = BOOT_SSH_NOT_UEFI;  /* a boot without it */
    slmos_boot_ssh.passwd.status = BOOT_SSH_NOT_UEFI;
    boot_ssh_latch_source();
    TEST_ASSERT_FALSE(boot_ssh_active());
    slmos_boot_ssh.key.status = BOOT_SSH_READ;
    TEST_ASSERT_FALSE(boot_ssh_active());

    memcpy(&slmos_boot_ssh, &saved, sizeof(slmos_boot_ssh));
    boot_ssh_latch_source();
}

static void test_take_hands_over_once_and_wipes(void)
{
    uint8_t out[64];
    size_t len = 99;
    uint32_t verdict = 99;

    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_OK,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_HOST_KEY, out, sizeof(out), &len,
                      &verdict, NULL));
    TEST_ASSERT_EQUAL_UINT32(64, len);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_OK, verdict);
    TEST_ASSERT_EQUAL_INT(0, memcmp(out, k_seed, 32));
    TEST_ASSERT_EQUAL_INT(0, memcmp(out + 32, k_pub, 32));
    /* The private key is no longer in the record. */
    TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)));
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_TAKEN, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(0, g_rec.key.len);

    /* A second take reports the outcome and hands nothing over. */
    memset(out, 0xEE, sizeof(out));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_OK,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_HOST_KEY, out, sizeof(out), &len,
                      NULL, NULL));
    TEST_ASSERT_EQUAL_UINT32(0, len);
    TEST_ASSERT_EQUAL_UINT8(0xEE, out[0]);
    /* The other file was not touched. */
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_ABSENT,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_PASSWD, out, sizeof(out), &len,
                      NULL, NULL));
}

static void take_refused(uint32_t kind, uint32_t want_verdict)
{
    uint8_t out[BOOT_SSH_PASSWD_PAYLOAD_MAX];
    size_t len = 99;
    uint32_t verdict = 0;
    struct boot_ssh_file *f = kind == BOOT_SSH_KIND_HOST_KEY ? &g_rec.key
                                                            : &g_rec.passwd;

    memset(out, 0xEE, sizeof(out));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_REFUSED,
        boot_ssh_take(&g_rec, kind, out, sizeof(out), &len, &verdict, NULL));
    TEST_ASSERT_EQUAL_UINT32(want_verdict, verdict);
    TEST_ASSERT_EQUAL_UINT32(0, len);
    TEST_ASSERT_EQUAL_UINT8(0xEE, out[0]);          /* nothing handed over */
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_REFUSED, f->status);
    TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)) ||
                     kind != BOOT_SSH_KIND_HOST_KEY);
    TEST_ASSERT_TRUE(all_zero(g_rec.passwd_data, sizeof(g_rec.passwd_data)) ||
                     kind != BOOT_SSH_KIND_PASSWD);
    /* And it stays refused, with the same reason. */
    verdict = 0;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_REFUSED,
        boot_ssh_take(&g_rec, kind, out, sizeof(out), &len, &verdict, NULL));
    TEST_ASSERT_EQUAL_UINT32(want_verdict, verdict);
}

static void test_take_refuses_what_the_stub_could_not_read(void)
{
    uint8_t out[64];
    size_t len = 0;
    uint64_t efi = 0;

    rec_empty(&g_rec);
    g_rec.key.status = BOOT_SSH_READ_ERROR;
    g_rec.key.efi_status = EFI_DEVICE_ERROR;
    memset(g_rec.key_data, 0x5A, sizeof(g_rec.key_data));
    take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_READ_ERROR);
    (void)boot_ssh_take(&g_rec, BOOT_SSH_KIND_HOST_KEY, out, sizeof(out), &len,
                        NULL, &efi);
    TEST_ASSERT_TRUE(efi == EFI_DEVICE_ERROR);

    rec_empty(&g_rec);
    g_rec.passwd.status = BOOT_SSH_TOO_BIG;
    take_refused(BOOT_SSH_KIND_PASSWD, BOOT_SSH_V_TOO_BIG);

    /* A status the stub never writes: the record itself is damaged. */
    rec_empty(&g_rec);
    g_rec.key.status = 0xDEAD;
    take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_READ_ERROR);
    rec_empty(&g_rec);
    g_rec.key.status = 0;
    take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_READ_ERROR);
}

static void test_take_refuses_bad_files_and_bad_lengths(void)
{
    /* Damaged payload. */
    rec_empty(&g_rec);
    size_t n = make_key_file(g_file);
    g_file[60] ^= 0x04;
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, n);
    take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_CHECKSUM);

    /* Truncated: the stub read fewer bytes than the header says. */
    rec_empty(&g_rec);
    n = make_passwd_file(g_file, GOLDEN_LINE GOLDEN_LINE);
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file, n - strlen(GOLDEN_LINE));
    take_refused(BOOT_SSH_KIND_PASSWD, BOOT_SSH_V_LENGTH);

    /* A length that does not fit the record's array is not followed. */
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file));
    g_rec.key.len = sizeof(g_rec.key_data) + 1u;
    take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_TOO_BIG);
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file, make_passwd_file(g_file, GOLDEN_LINE));
    g_rec.passwd.len = 0xFFFFFFFFu;
    take_refused(BOOT_SSH_KIND_PASSWD, BOOT_SSH_V_TOO_BIG);

    /* A caller buffer smaller than the payload: refused, not cut. */
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file));
    uint8_t small[63];
    size_t len = 99;
    uint32_t verdict = 0;
    memset(small, 0xEE, sizeof(small));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_REFUSED,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_HOST_KEY, small, sizeof(small),
                      &len, &verdict, NULL));
    TEST_ASSERT_EQUAL_UINT32(0, len);
    TEST_ASSERT_EQUAL_UINT8(0xEE, small[0]);
    TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)));
}

static void test_take_without_the_stub(void)
{
    uint8_t out[64];
    size_t len = 99;
    memset(&g_rec, 0, sizeof(g_rec));
    g_rec.key.status = BOOT_SSH_NOT_UEFI;
    g_rec.passwd.status = BOOT_SSH_NOT_UEFI;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_NOT_UEFI,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_HOST_KEY, out, sizeof(out), &len,
                      NULL, NULL));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_NOT_UEFI,
        boot_ssh_take(&g_rec, 9u, out, sizeof(out), &len, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_NOT_UEFI,
        boot_ssh_take(NULL, BOOT_SSH_KIND_HOST_KEY, out, sizeof(out), &len,
                      NULL, NULL));
    TEST_ASSERT_EQUAL_UINT32(0, len);
}

static void test_wipe_leaves_nothing_to_take(void)
{
    uint8_t out[64];
    size_t len = 99;
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file));
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file, make_passwd_file(g_file, GOLDEN_LINE));
    boot_ssh_wipe(&g_rec);
    TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)));
    TEST_ASSERT_TRUE(all_zero(g_rec.passwd_data, sizeof(g_rec.passwd_data)));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_ABSENT,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_HOST_KEY, out, sizeof(out), &len,
                      NULL, NULL));
    boot_ssh_wipe(NULL);
}

/* kernel_main's check of the loaded image's record after a relocation
 * (review C8): it counts what the stub's wipe or boot.S's wipe left. */
static void test_loaded_copy_check_counts_what_is_left(void)
{
    static struct boot_ssh_record loaded;
    size_t left = 99;

    /* No second copy: the stub read nothing, or the image did not move. */
    TEST_ASSERT_FALSE(boot_ssh_loaded_copy_check(BOOT_SSH_LOADED_AT_NONE, &g_rec, &left));
    TEST_ASSERT_EQUAL_UINT32(0, left);
    TEST_ASSERT_FALSE(boot_ssh_loaded_copy_check(0, &g_rec, &left));
    TEST_ASSERT_FALSE(boot_ssh_loaded_copy_check((uint64_t)(uintptr_t)&g_rec, &g_rec, &left));
    TEST_ASSERT_FALSE(boot_ssh_loaded_copy_check((uint64_t)(uintptr_t)&loaded + 1u, &g_rec, &left));

    /* A loaded record still holding both files is counted... */
    rec_empty(&loaded);
    rec_put(&loaded, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file));
    rec_put(&loaded, BOOT_SSH_KIND_PASSWD, g_file, make_passwd_file(g_file, GOLDEN_LINE));
    TEST_ASSERT_TRUE(boot_ssh_loaded_copy_check((uint64_t)(uintptr_t)&loaded, &g_rec, &left));
    TEST_ASSERT_TRUE(left > 100u);
    /* ...a single byte at either end of the range too... */
    boot_ssh_wipe(&loaded);
    loaded.key_data[0] = 1;
    TEST_ASSERT_TRUE(boot_ssh_loaded_copy_check((uint64_t)(uintptr_t)&loaded, &g_rec, &left));
    TEST_ASSERT_EQUAL_UINT32(1, left);
    loaded.key_data[0] = 0;
    ((uint8_t *)&loaded)[sizeof(loaded) - 1u] = 1;
    TEST_ASSERT_TRUE(boot_ssh_loaded_copy_check((uint64_t)(uintptr_t)&loaded, &g_rec, &left));
    TEST_ASSERT_EQUAL_UINT32(1, left);
    ((uint8_t *)&loaded)[sizeof(loaded) - 1u] = 0;
    /* ...and the headers, which both wipes keep, are not. */
    TEST_ASSERT_TRUE(boot_ssh_loaded_copy_check((uint64_t)(uintptr_t)&loaded, &g_rec, &left));
    TEST_ASSERT_EQUAL_UINT32(0, left);
    TEST_ASSERT_TRUE(loaded.key.status != 0);
}

static void test_live_record_is_the_boots_and_in_data(void)
{
    extern char __bss_start[], __bss_end[];
    const char *p = (const char *)&slmos_boot_ssh;
    /* Only the EFI stub of a NET_SSHD image fills the record, and it
     * fills both halves. */
    if (slmos_boot_source != BOOT_SOURCE_UEFI) {
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_NOT_UEFI, g_boot_key_status);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_NOT_UEFI, g_boot_pw_status);
    } else {
#if defined(NET_SSHD)
        TEST_ASSERT_NOT_EQUAL(BOOT_SSH_NOT_UEFI, g_boot_key_status);
        TEST_ASSERT_NOT_EQUAL(BOOT_SSH_NOT_UEFI, g_boot_pw_status);
#else
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_NOT_UEFI, g_boot_key_status);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_NOT_UEFI, g_boot_pw_status);
#endif
    }
    /* The harness set the stub's record aside: the tests run as on a
     * boot without one. */
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_NOT_UEFI, slmos_boot_ssh.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_NOT_UEFI, slmos_boot_ssh.passwd.status);
    TEST_ASSERT_FALSE(boot_ssh_active());
    /* .data, not .bss: the stub's write must survive the BSS clear. */
    TEST_ASSERT_TRUE(p + sizeof(slmos_boot_ssh) <= __bss_start || p >= __bss_end);
}

/* ------------------------------------------------------------------ */
/* Stub: efi_ssh_load() against a fake firmware                        */
/* ------------------------------------------------------------------ */

/*
 * The fake has an image handle, whose loaded-image protocol names the
 * volume the image was "loaded from" (fw.boot, the first volume added
 * unless a test says otherwise), and any number of other volumes. The
 * stub may ask the image handle for its loaded-image protocol and the
 * boot volume for its file system, and nothing else: LocateHandleBuffer,
 * ConnectController, a device-path lookup and any call on another volume
 * are counted, and assert_tidy() fails on each.
 */
#define FAKE_VOLS       40
#define FAKE_HANDLES    16
#define NO_FAULT        UINT64_MAX

struct fake_file {
    bool present;
    const uint8_t *data;
    uint64_t size;
    uint64_t read_error_at;     /* EFI_DEVICE_ERROR at this offset */
    efi_status_t open_error;    /* returned by Open instead of a handle */
    bool open_null;             /* Open succeeds with no handle */
    uint64_t chunk;             /* bytes per Read call; 0: all asked for */
};

struct fake_volume {
    bool nvme;
    bool has_dir;
    efi_status_t dir_error;     /* returned by Open of \slmos\ssh */
    bool dir_null;              /* that Open succeeds with no handle */
    efi_status_t sfs_error;     /* returned by HandleProtocol(file system) */
    bool sfs_null;              /* HandleProtocol succeeds with no protocol */
    efi_status_t volume_error;  /* returned by OpenVolume */
    bool volume_null;           /* OpenVolume succeeds with no root */
    uint32_t sfs_lookups;       /* HandleProtocol(file system) calls made */
    uint32_t opens;             /* OpenVolume calls made */
    struct fake_file key;
    struct fake_file passwd;
    struct fake_file marker;    /* \slmos\ssh\installing */
    bool marker_null;           /* its Open succeeds with no handle */
};

struct fake_handle {
    efi_file_protocol_t p;      /* first: the protocol pointer is this */
    struct fake_volume *vol;
    int what;       /* 0 root, 1 the directory, 2 key, 3 passwd, 4 marker */
    uint64_t pos;
    bool open;
};

static struct {
    struct fake_volume vols[FAKE_VOLS];
    uint32_t n_vols;
    struct fake_handle handles[FAKE_HANDLES];
    struct fake_volume *boot;   /* the volume the image was loaded from */
    efi_loaded_image_protocol_t li;
    efi_status_t li_error;      /* returned by HandleProtocol(loaded image) */
    bool li_null;               /* ...which succeeds with no protocol */
    bool li_no_device;          /* the protocol's DeviceHandle is NULL */
    uint32_t li_lookups;        /* HandleProtocol(loaded image) calls made */
    uint32_t key_opens;
    uint32_t pw_opens;
    uint32_t marker_opens;
    uint32_t bad;
    uint32_t volumes_opened;
    uint32_t forbidden;         /* calls the stub must never make */
} fw;

/* The image handle: any address that is not a volume. */
static uint8_t fake_image_tag;
#define FAKE_IMAGE  ((efi_handle_t)&fake_image_tag)

static efi_simple_file_system_protocol_t fake_sfs[FAKE_VOLS];
static efi_boot_services_t fake_bs;
static efi_system_table_t fake_st;

static efi_status_t fake_open(efi_file_protocol_t *self, efi_file_protocol_t **out,
                              const uint16_t *name, uint64_t mode, uint64_t attrs);

static bool wide_eq(const uint16_t *a, const uint16_t *b)
{
    while (*a != 0 && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static efi_status_t fake_close(efi_file_protocol_t *self)
{
    struct fake_handle *h = (struct fake_handle *)self;
    if (!h->open) {
        fw.bad++;
    }
    h->open = false;
    return EFI_SUCCESS;
}

static efi_status_t fake_read(efi_file_protocol_t *self, uint64_t *size, void *buf)
{
    struct fake_handle *h = (struct fake_handle *)self;
    struct fake_file *f = h->what == 2 ? &h->vol->key : &h->vol->passwd;

    /* Only the two files are read: never a directory, never the marker. */
    if ((h->what != 2 && h->what != 3) || !h->open) {
        fw.bad++;
        return EFI_DEVICE_ERROR;
    }
    uint64_t want = *size;
    if (f->chunk != 0 && want > f->chunk) {
        want = f->chunk;
    }
    uint64_t avail = h->pos < f->size ? f->size - h->pos : 0;
    uint64_t n = want < avail ? want : avail;
    if (f->read_error_at != NO_FAULT && f->read_error_at < h->pos + n + 1u) {
        *size = 0;
        return EFI_DEVICE_ERROR;
    }
    memcpy(buf, f->data + h->pos, n);
    h->pos += n;
    *size = n;
    return EFI_SUCCESS;
}

static struct fake_handle *fake_new_handle(struct fake_volume *v, int what)
{
    for (uint32_t i = 0; i < FAKE_HANDLES; i++) {
        struct fake_handle *h = &fw.handles[i];
        if (!h->open) {
            *h = (struct fake_handle){ .vol = v, .what = what, .open = true };
            h->p.open = fake_open;
            h->p.close = fake_close;
            h->p.read = fake_read;
            return h;
        }
    }
    fw.bad++;
    return &fw.handles[0];
}

static efi_status_t fake_open(efi_file_protocol_t *self, efi_file_protocol_t **out,
                              const uint16_t *name, uint64_t mode, uint64_t attrs)
{
    struct fake_handle *h = (struct fake_handle *)self;
    (void)attrs;
    if (mode != EFI_FILE_MODE_READ) {
        fw.bad++;               /* the stub never opens for writing */
    }
    if (h->what == 0) {
        static const uint16_t dir[] = u"\\slmos\\ssh";
        if (!wide_eq(name, dir)) {
            return EFI_NOT_FOUND;
        }
        if (h->vol->dir_error != EFI_SUCCESS) {
            return h->vol->dir_error;
        }
        if (!h->vol->has_dir) {
            return EFI_NOT_FOUND;
        }
        if (h->vol->dir_null) {
            *out = NULL;
            return EFI_SUCCESS;
        }
        *out = &fake_new_handle(h->vol, 1)->p;
        return EFI_SUCCESS;
    }
    static const uint16_t key_name[] = u"host_ed25519_key";
    static const uint16_t pw_name[] = u"passwd";
    /* The install marker's name as the kernel header and the deploy
     * script spell it, widened: the stub's own u"..." must match. */
    static const char mark_name8[] = BOOT_SSH_INSTALL_MARKER;
    uint16_t mark_name[sizeof(mark_name8)];
    for (size_t i = 0; i < sizeof(mark_name8); i++) {
        mark_name[i] = (uint16_t)(uint8_t)mark_name8[i];
    }
    struct fake_file *f = NULL;
    int what = 0;
    if (h->what == 1 && wide_eq(name, key_name)) {
        f = &h->vol->key;
        what = 2;
        fw.key_opens++;
    } else if (h->what == 1 && wide_eq(name, pw_name)) {
        f = &h->vol->passwd;
        what = 3;
        fw.pw_opens++;
    } else if (h->what == 1 && wide_eq(name, mark_name)) {
        f = &h->vol->marker;
        what = 4;
        fw.marker_opens++;
        /* The marker is asked about before either file is opened. */
        if (fw.key_opens != 0 || fw.pw_opens != 0) {
            fw.bad++;
        }
    }
    if (f == NULL || !f->present) {
        return EFI_NOT_FOUND;
    }
    if (f->open_error != EFI_SUCCESS) {
        return f->open_error;
    }
    if ((what == 4 && h->vol->marker_null) || f->open_null) {
        *out = NULL;
        return EFI_SUCCESS;
    }
    *out = &fake_new_handle(h->vol, what)->p;
    return EFI_SUCCESS;
}

static efi_status_t fake_open_volume(efi_simple_file_system_protocol_t *self,
                                     efi_file_protocol_t **root)
{
    struct fake_volume *v = &fw.vols[self - fake_sfs];
    v->opens++;
    if (v->volume_error != EFI_SUCCESS) {
        return v->volume_error;
    }
    if (v->volume_null) {
        *root = NULL;
        return EFI_SUCCESS;
    }
    fw.volumes_opened++;
    *root = &fake_new_handle(v, 0)->p;
    return EFI_SUCCESS;
}

#define SFS_DATA1   0x964e5b22U
#define LI_DATA1    0x5b1b31a1U

static efi_status_t fake_handle_protocol(efi_handle_t handle,
                                         const efi_guid_t *guid, void **out)
{
    static const efi_guid_t li_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    static const efi_guid_t sfs_guid = EFI_SIMPLE_FILE_SYSTEM_GUID;

    if (handle == FAKE_IMAGE) {
        /* The whole GUID: a wrong byte in the stub's copy fails here. */
        if (memcmp(guid, &li_guid, sizeof(li_guid)) != 0) {
            fw.forbidden++;
            return EFI_UNSUPPORTED;
        }
        fw.li_lookups++;
        if (fw.li_error != EFI_SUCCESS) {
            return fw.li_error;
        }
        if (fw.li_null) {
            *out = NULL;
            return EFI_SUCCESS;
        }
        memset(&fw.li, 0, sizeof(fw.li));
        fw.li.revision = 0x1000;
        fw.li.parent_handle = &fw.li;       /* not a volume */
        fw.li.system_table = &fake_st;
        fw.li.device_handle = fw.li_no_device ? NULL : (efi_handle_t)fw.boot;
        *out = &fw.li;
        return EFI_SUCCESS;
    }
    struct fake_volume *v = (struct fake_volume *)handle;
    uint32_t idx = (uint32_t)(v - fw.vols);
    if (handle == NULL || idx >= fw.n_vols) {
        fw.bad++;
        return EFI_NOT_FOUND;
    }
    if (memcmp(guid, &sfs_guid, sizeof(sfs_guid)) != 0) {
        fw.forbidden++;         /* a device path, block I/O, anything else */
        return EFI_UNSUPPORTED;
    }
    v->sfs_lookups++;
    if (v->sfs_error != EFI_SUCCESS) {
        return v->sfs_error;
    }
    *out = v->sfs_null ? NULL : (void *)&fake_sfs[idx];
    return EFI_SUCCESS;
}

/*
 * The stub must not look for volumes. These answer the way the firmware
 * did in review round 3, C1 (out of resources), so a stub that did call
 * them would also get the wrong result, not just a count.
 */
static efi_status_t fake_locate_handle_buffer(uint32_t search,
                                              const efi_guid_t *guid, void *key,
                                              uint64_t *n, efi_handle_t **out)
{
    (void)search;
    (void)guid;
    (void)key;
    (void)n;
    (void)out;
    fw.forbidden++;
    return EFI_OUT_OF_RESOURCES;
}

static efi_status_t fake_connect_controller(efi_handle_t controller,
                                            efi_handle_t *driver_image,
                                            void *remaining_path, bool recursive)
{
    (void)controller;
    (void)driver_image;
    (void)remaining_path;
    (void)recursive;
    fw.forbidden++;
    return EFI_OUT_OF_RESOURCES;
}

static efi_status_t fake_free_pool(void *buf)
{
    (void)buf;
    fw.forbidden++;             /* the stub allocates nothing */
    return EFI_SUCCESS;
}

static void fw_reset(void)
{
    memset(&fw, 0, sizeof(fw));
    fake_bs = (efi_boot_services_t){
        .free_pool = fake_free_pool,
        .handle_protocol = fake_handle_protocol,
        .connect_controller = fake_connect_controller,
        .locate_handle_buffer = fake_locate_handle_buffer,
    };
    fake_st = (efi_system_table_t){ .boot_services = &fake_bs };
    for (uint32_t i = 0; i < FAKE_VOLS; i++) {
        fake_sfs[i].open_volume = fake_open_volume;
    }
    /* What a boot without the stub leaves, with junk in the arrays. */
    memset(&g_rec, 0xA5, sizeof(g_rec));
    g_rec.key.status = BOOT_SSH_NOT_UEFI;
    g_rec.passwd.status = BOOT_SSH_NOT_UEFI;
}

static struct fake_volume *add_volume(bool nvme, bool has_dir)
{
    struct fake_volume *v = &fw.vols[fw.n_vols++];
    v->nvme = nvme;
    v->has_dir = has_dir;
    if (fw.boot == NULL) {
        fw.boot = v;            /* the first one, unless the test moves it */
    }
    return v;
}

static void set_file(struct fake_file *f, const uint8_t *data, uint64_t size);

/* A volume that is not the boot volume, holding a whole, valid key and
 * user file: files the stub must never read. */
static uint8_t g_other_key[BOOT_SSH_KEY_FILE_MAX];
static uint8_t g_other_pw[BOOT_SSH_PASSWD_FILE_MAX];

static struct fake_volume *add_other_volume_with_files(bool nvme)
{
    struct fake_volume *boot = fw.boot;
    struct fake_volume *v = add_volume(nvme, true);
    size_t kn = make_key_file(g_other_key);
    size_t pn = make_passwd_file(g_other_pw, GOLDEN_LINE);
    set_file(&v->key, g_other_key, kn);
    set_file(&v->passwd, g_other_pw, pn);
    fw.boot = boot;             /* NULL stays NULL: the caller sets it */
    return v;
}

static void set_file(struct fake_file *f, const uint8_t *data, uint64_t size)
{
    *f = (struct fake_file){ .present = true, .data = data, .size = size,
                             .read_error_at = NO_FAULT };
}

static void assert_tidy(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, fw.bad);
    for (uint32_t i = 0; i < FAKE_HANDLES; i++) {
        TEST_ASSERT_FALSE(fw.handles[i].open);
    }
    /* No search for volumes, no device path, no allocation; the image
     * handle asked once; and no volume but the boot volume touched. */
    TEST_ASSERT_EQUAL_UINT32(0, fw.forbidden);
    TEST_ASSERT_EQUAL_UINT32(1, fw.li_lookups);
    for (uint32_t i = 0; i < fw.n_vols; i++) {
        if (&fw.vols[i] != fw.boot) {
            TEST_ASSERT_EQUAL_UINT32(0, fw.vols[i].sfs_lookups);
            TEST_ASSERT_EQUAL_UINT32(0, fw.vols[i].opens);
        } else {
            TEST_ASSERT_TRUE(fw.vols[i].sfs_lookups <= 1u);
            TEST_ASSERT_TRUE(fw.vols[i].opens <= 1u);
        }
    }
}

static void test_stub_delivers_both_files(void)
{
    fw_reset();
    size_t kn = make_key_file(g_file);
    size_t pn = make_passwd_file(g_file2, GOLDEN_LINE);
    struct fake_volume *v = add_volume(true, true);
    set_file(&v->key, g_file, kn);
    set_file(&v->passwd, g_file2, pn);

    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(kn, g_rec.key.len);
    TEST_ASSERT_EQUAL_INT(0, memcmp(g_rec.key_data, g_file, kn));
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.passwd.status);
    TEST_ASSERT_EQUAL_UINT32(pn, g_rec.passwd.len);
    TEST_ASSERT_EQUAL_INT(0, memcmp(g_rec.passwd_data, g_file2, pn));
    /* The junk past the file is gone: nothing uninitialised is kept. */
    TEST_ASSERT_TRUE(all_zero(g_rec.passwd_data + pn,
                              sizeof(g_rec.passwd_data) - pn));
    assert_tidy();

    /* And the kernel side accepts what the stub left. */
    uint8_t out[64];
    size_t len = 0;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_OK,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_HOST_KEY, out, sizeof(out), &len,
                      NULL, NULL));
    TEST_ASSERT_EQUAL_INT(0, memcmp(out, k_seed, 32));
}

static void test_stub_reads_in_short_pieces(void)
{
    fw_reset();
    size_t pn = make_passwd_file(g_file2, GOLDEN_LINE GOLDEN_LINE);
    struct fake_volume *v = add_volume(true, true);
    set_file(&v->passwd, g_file2, pn);
    v->passwd.chunk = 7;
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.passwd.status);
    TEST_ASSERT_EQUAL_UINT32(pn, g_rec.passwd.len);
    TEST_ASSERT_EQUAL_INT(0, memcmp(g_rec.passwd_data, g_file2, pn));
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_ABSENT, g_rec.key.status);
    assert_tidy();
}

static void test_stub_no_directory_is_absent(void)
{
    /* The boot volume opens and has no \slmos\ssh: "absent" with the
     * firmware's EFI_NOT_FOUND, never "the stub did not run", whatever
     * the medium. */
    for (int nvme = 0; nvme < 2; nvme++) {
        fw_reset();
        add_volume(nvme != 0, false);
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_ABSENT, g_rec.key.status);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_ABSENT, g_rec.passwd.status);
        TEST_ASSERT_TRUE(g_rec.key.efi_status == EFI_NOT_FOUND);
        TEST_ASSERT_TRUE(g_rec.passwd.efi_status == EFI_NOT_FOUND);
        TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)));
        TEST_ASSERT_TRUE(all_zero(g_rec.passwd_data, sizeof(g_rec.passwd_data)));
        TEST_ASSERT_EQUAL_UINT32(1, fw.volumes_opened);
        assert_tidy();
    }
}

static void test_stub_one_file_missing(void)
{
    fw_reset();
    size_t pn = make_passwd_file(g_file2, GOLDEN_LINE);
    struct fake_volume *v = add_volume(true, true);
    set_file(&v->passwd, g_file2, pn);
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_ABSENT, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.passwd.status);
    assert_tidy();
}

/*
 * Review round 3, C1 and C5: the files come from the volume the image
 * was loaded from, whatever its medium and wherever the firmware would
 * list it; a second volume with valid files is never opened.
 */
static void test_stub_reads_only_the_boot_volume(void)
{
    static uint8_t mine[BOOT_SSH_KEY_FILE_MAX];
    memset(mine, 0x33, sizeof(mine));       /* not the other volume's key */

    /* boot_nvme: the boot volume's medium; the other volume is the other
     * medium. boot_first: which of the two the firmware has first. */
    for (int boot_nvme = 0; boot_nvme < 2; boot_nvme++) {
        for (int boot_first = 0; boot_first < 2; boot_first++) {
            fw_reset();
            struct fake_volume *boot = NULL;
            if (boot_first == 0) {
                add_other_volume_with_files(boot_nvme == 0);
            }
            fw.boot = boot = add_volume(boot_nvme != 0, true);
            set_file(&boot->key, mine, sizeof(mine));
            if (boot_first != 0) {
                add_other_volume_with_files(boot_nvme == 0);
            }
            efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
            TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.key.status);
            TEST_ASSERT_EQUAL_INT(0, memcmp(g_rec.key_data, mine, sizeof(mine)));
            /* The boot volume has no user file: absent, not the other
             * volume's. */
            TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_ABSENT, g_rec.passwd.status);
            TEST_ASSERT_TRUE(all_zero(g_rec.passwd_data,
                                      sizeof(g_rec.passwd_data)));
            TEST_ASSERT_EQUAL_UINT32(1, fw.key_opens);
            TEST_ASSERT_EQUAL_UINT32(1, fw.volumes_opened);
            assert_tidy();
        }
    }
}

/*
 * Review round 3, C2: after `--ssh-state-clear` the boot volume has no
 * \slmos\ssh. The boot must then have no stored key and no users, even
 * with whole, valid files on other volumes.
 */
static void test_stub_clear_then_boot_reads_no_other_volume(void)
{
    fw_reset();
    add_other_volume_with_files(false);     /* an SD card */
    struct fake_volume *boot = add_volume(true, false);
    fw.boot = boot;
    add_other_volume_with_files(true);      /* a second NVMe volume */
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_ABSENT, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_ABSENT, g_rec.passwd.status);
    TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)));
    TEST_ASSERT_TRUE(all_zero(g_rec.passwd_data, sizeof(g_rec.passwd_data)));
    TEST_ASSERT_EQUAL_UINT32(0, fw.key_opens);
    TEST_ASSERT_EQUAL_UINT32(1, fw.volumes_opened);
    TEST_ASSERT_EQUAL_UINT32(1, boot->opens);
    assert_tidy();

    /* The kernel side: "no file", so a key for this boot and no users. */
    uint8_t out[64];
    size_t len = 99;
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_ABSENT,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_HOST_KEY, out, sizeof(out), &len,
                      NULL, NULL));
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_ABSENT,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_PASSWD, g_file, sizeof(g_file),
                      &len, NULL, NULL));
}

static void test_stub_read_error_is_recorded_and_wiped(void)
{
    fw_reset();
    size_t kn = make_key_file(g_file);
    size_t pn = make_passwd_file(g_file2, GOLDEN_LINE);
    struct fake_volume *v = add_volume(true, true);
    set_file(&v->key, g_file, kn);
    v->key.chunk = 40;
    v->key.read_error_at = 60;      /* the second Read fails */
    set_file(&v->passwd, g_file2, pn);
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.key.status);
    TEST_ASSERT_TRUE(g_rec.key.efi_status == EFI_DEVICE_ERROR);
    TEST_ASSERT_EQUAL_UINT32(0, g_rec.key.len);
    /* The 40 bytes that did arrive are not left behind. */
    TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)));
    /* The other file is still read. */
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.passwd.status);
    assert_tidy();
    take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_READ_ERROR);

    /* An Open that fails for another reason than "not found". */
    fw_reset();
    v = add_volume(true, true);
    set_file(&v->key, g_file, kn);
    v->key.open_error = EFI_DEVICE_ERROR;
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_ABSENT, g_rec.passwd.status);
    assert_tidy();
}

static void test_stub_no_fallback_to_another_volume(void)
{
    /* The boot volume's key cannot be read; readable copies of both files
     * are on another volume. They are not used. */
    fw_reset();
    size_t kn = make_key_file(g_file);
    struct fake_volume *boot = add_volume(true, true);
    set_file(&boot->key, g_file, kn);
    boot->key.read_error_at = 0;
    add_other_volume_with_files(false);
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_ABSENT, g_rec.passwd.status);
    TEST_ASSERT_EQUAL_UINT32(1, fw.key_opens);
    assert_tidy();

    /* The boot volume's files are both over their bounds. */
    static uint8_t big[BOOT_SSH_PASSWD_FILE_MAX + 1u];
    memset(big, 0x66, sizeof(big));
    fw_reset();
    boot = add_volume(false, true);
    set_file(&boot->key, big, BOOT_SSH_KEY_FILE_MAX + 1u);
    set_file(&boot->passwd, big, sizeof(big));
    add_other_volume_with_files(true);
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_TOO_BIG, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_TOO_BIG, g_rec.passwd.status);
    assert_tidy();
}

/* Statuses a firmware call can fail with. EFI_NOT_FOUND is among them on
 * purpose: only at the directory and file lookups does it mean "absent". */
static const efi_status_t k_fail[] = {
    EFI_LOAD_ERROR, EFI_UNSUPPORTED, EFI_DEVICE_ERROR, EFI_OUT_OF_RESOURCES,
    EFI_NOT_FOUND,
};
#define N_FAIL  (sizeof(k_fail) / sizeof(k_fail[0]))

/* Step 4 and the file lookups: a failure other than EFI_NOT_FOUND is a
 * read error, never "absent", and no other volume stands in. */
static void test_stub_directory_or_file_failure_is_refused(void)
{
    size_t kn = make_key_file(g_file);
    size_t pn = make_passwd_file(g_file2, GOLDEN_LINE);

    for (size_t i = 0; i < N_FAIL; i++) {
        if (k_fail[i] == EFI_NOT_FOUND) {
            continue;       /* test_stub_no_directory_is_absent */
        }
        /* The directory. */
        fw_reset();
        struct fake_volume *boot = add_volume(true, true);
        set_file(&boot->key, g_file, kn);
        boot->dir_error = k_fail[i];
        add_other_volume_with_files(false);
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.key.status);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.passwd.status);
        TEST_ASSERT_TRUE(g_rec.key.efi_status == k_fail[i]);
        TEST_ASSERT_TRUE(g_rec.passwd.efi_status == k_fail[i]);
        TEST_ASSERT_EQUAL_UINT32(0, fw.key_opens);
        assert_tidy();
        take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_READ_ERROR);
        take_refused(BOOT_SSH_KIND_PASSWD, BOOT_SSH_V_READ_ERROR);

        /* One file's Open; the other file is still read. */
        fw_reset();
        boot = add_volume(true, true);
        set_file(&boot->key, g_file, kn);
        set_file(&boot->passwd, g_file2, pn);
        boot->passwd.open_error = k_fail[i];
        add_other_volume_with_files(false);
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.key.status);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.passwd.status);
        TEST_ASSERT_TRUE(g_rec.passwd.efi_status == k_fail[i]);
        assert_tidy();
    }

    /* The directory's Open succeeds and hands back no handle: a failure,
     * not dereferenced. */
    fw_reset();
    struct fake_volume *boot = add_volume(true, true);
    set_file(&boot->key, g_file, kn);
    boot->dir_null = true;
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.passwd.status);
    TEST_ASSERT_TRUE(g_rec.key.efi_status == EFI_DEVICE_ERROR);
    assert_tidy();

    /* The same from one file's Open (review round 4, C13): a read error
     * whose recorded status is a failure, not EFI_SUCCESS; the other file
     * is still read. Each file in turn. */
    for (int which = 0; which < 2; which++) {
        fw_reset();
        boot = add_volume(true, true);
        set_file(&boot->key, g_file, kn);
        set_file(&boot->passwd, g_file2, pn);
        struct boot_ssh_file *bad = which == 0 ? &g_rec.key : &g_rec.passwd;
        struct boot_ssh_file *good = which == 0 ? &g_rec.passwd : &g_rec.key;
        (which == 0 ? &boot->key : &boot->passwd)->open_null = true;
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, bad->status);
        TEST_ASSERT_TRUE(bad->efi_status == EFI_DEVICE_ERROR);
        TEST_ASSERT_EQUAL_UINT32(0, bad->len);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, good->status);
        assert_tidy();
        take_refused(which == 0 ? BOOT_SSH_KIND_HOST_KEY : BOOT_SSH_KIND_PASSWD,
                     BOOT_SSH_V_READ_ERROR);
    }
}

/* Both files undetermined with the firmware's status, no file opened, and
 * the kernel side refuses each (review C2). */
static void assert_undetermined(efi_status_t want)
{
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_UNDETERMINED, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_UNDETERMINED, g_rec.passwd.status);
    TEST_ASSERT_TRUE(g_rec.key.efi_status == want);
    TEST_ASSERT_TRUE(g_rec.passwd.efi_status == want);
    TEST_ASSERT_EQUAL_UINT32(0, g_rec.key.len);
    TEST_ASSERT_EQUAL_UINT32(0, g_rec.passwd.len);
    TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)));
    TEST_ASSERT_TRUE(all_zero(g_rec.passwd_data, sizeof(g_rec.passwd_data)));
    TEST_ASSERT_EQUAL_UINT32(0, fw.key_opens);
    assert_tidy();

    uint64_t status = 0;
    uint32_t verdict = 0;
    size_t len = 99;
    uint8_t out[64];
    TEST_ASSERT_EQUAL_INT(BOOT_SSH_TAKE_REFUSED,
        boot_ssh_take(&g_rec, BOOT_SSH_KIND_HOST_KEY, out, sizeof(out), &len,
                      &verdict, &status));
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_UNDETERMINED, verdict);
    TEST_ASSERT_TRUE(status == want);
    TEST_ASSERT_EQUAL_UINT32(0, len);
    take_refused(BOOT_SSH_KIND_PASSWD, BOOT_SSH_V_UNDETERMINED);
}

/* A boot volume with both files, and another volume with both files: the
 * fixture for every "undetermined" case. Neither may be read. */
static struct fake_volume *boot_and_other_with_files(void)
{
    size_t kn = make_key_file(g_file);
    size_t pn = make_passwd_file(g_file2, GOLDEN_LINE);
    fw_reset();
    struct fake_volume *boot = add_volume(true, true);
    set_file(&boot->key, g_file, kn);
    set_file(&boot->passwd, g_file2, pn);
    add_other_volume_with_files(false);
    return boot;
}

/* Step 1: the image handle's loaded-image protocol. */
static void test_stub_loaded_image_failure_is_not_absent(void)
{
    /* Every failure status, EFI_NOT_FOUND included: the firmware not
     * finding the protocol says nothing about the files. */
    for (size_t i = 0; i < N_FAIL; i++) {
        boot_and_other_with_files();
        fw.li_error = k_fail[i];
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(0, fw.volumes_opened);
        TEST_ASSERT_EQUAL_UINT32(0, fw.boot->sfs_lookups);
        assert_undetermined(k_fail[i]);
    }

    /* Success with no protocol is a failure too, and is not dereferenced. */
    boot_and_other_with_files();
    fw.li_null = true;
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(0, fw.boot->sfs_lookups);
    assert_undetermined(EFI_DEVICE_ERROR);

    /* An image with no device handle (started from memory) has no boot
     * volume: undetermined, and HandleProtocol is not called on NULL. */
    boot_and_other_with_files();
    fw.li_no_device = true;
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(0, fw.boot->sfs_lookups);
    assert_undetermined(EFI_NOT_FOUND);
}

/* Steps 2 and 3: the boot volume's file system and its root. */
static void test_stub_boot_volume_failure_is_not_absent(void)
{
    struct fake_volume *boot;

    for (size_t i = 0; i < N_FAIL; i++) {
        /* HandleProtocol(file system) on the boot volume. EFI_UNSUPPORTED
         * is "this device has no file system" (a network boot): still not
         * "absent". */
        boot = boot_and_other_with_files();
        boot->sfs_error = k_fail[i];
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(0, boot->opens);
        assert_undetermined(k_fail[i]);

        /* OpenVolume. */
        boot = boot_and_other_with_files();
        boot->volume_error = k_fail[i];
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(1, boot->opens);
        TEST_ASSERT_EQUAL_UINT32(0, fw.volumes_opened);
        assert_undetermined(k_fail[i]);
    }

    /* Each succeeding with nothing handed back. */
    boot = boot_and_other_with_files();
    boot->sfs_null = true;
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(0, boot->opens);
    assert_undetermined(EFI_DEVICE_ERROR);

    boot = boot_and_other_with_files();
    boot->volume_null = true;
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    assert_undetermined(EFI_DEVICE_ERROR);
}

/*
 * Review round 3, C4: what an install that stopped half way leaves. The
 * deploy script's marker is in \slmos\ssh from before its first change
 * to after its last; with it there the two files may be one old and one
 * new, each whole and valid. The stub reads neither and the kernel
 * refuses both.
 */
static void test_stub_install_marker_refuses_both(void)
{
    static const uint8_t nothing[1] = { 0 };
    size_t kn = make_key_file(g_file);
    size_t pn = make_passwd_file(g_file2, GOLDEN_LINE);
    struct fake_volume *boot;

    /* Both files whole and valid, and the marker (empty, as the script
     * makes it, or with bytes in it): neither file is even opened. */
    for (uint64_t size = 0; size < 2; size++) {
        boot = boot_and_other_with_files();
        set_file(&boot->marker, nothing, size);
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_PARTIAL, g_rec.key.status);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_PARTIAL, g_rec.passwd.status);
        TEST_ASSERT_EQUAL_UINT32(0, g_rec.key.len);
        TEST_ASSERT_EQUAL_UINT32(0, g_rec.passwd.len);
        TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)));
        TEST_ASSERT_TRUE(all_zero(g_rec.passwd_data, sizeof(g_rec.passwd_data)));
        TEST_ASSERT_EQUAL_UINT32(1, fw.marker_opens);
        TEST_ASSERT_EQUAL_UINT32(0, fw.key_opens);
        TEST_ASSERT_EQUAL_UINT32(0, fw.pw_opens);
        assert_tidy();
        take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_PARTIAL);
        take_refused(BOOT_SSH_KIND_PASSWD, BOOT_SSH_V_PARTIAL);
    }

    /* The mixed pairs themselves: only the key, or only the user file,
     * beside the marker. Still both refused, not one used and one
     * "absent". */
    for (int only_key = 0; only_key < 2; only_key++) {
        fw_reset();
        boot = add_volume(true, true);
        if (only_key != 0) {
            set_file(&boot->key, g_file, kn);
        } else {
            set_file(&boot->passwd, g_file2, pn);
        }
        set_file(&boot->marker, nothing, 0);
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_PARTIAL, g_rec.key.status);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_PARTIAL, g_rec.passwd.status);
        TEST_ASSERT_EQUAL_UINT32(0, fw.key_opens + fw.pw_opens);
        assert_tidy();
    }

    /* Whether the marker is there cannot be told: both refused as read
     * errors with the firmware's status, neither file opened. */
    for (size_t i = 0; i < N_FAIL; i++) {
        if (k_fail[i] == EFI_NOT_FOUND) {
            continue;       /* "no marker": every other stub test */
        }
        boot = boot_and_other_with_files();
        set_file(&boot->marker, nothing, 0);
        boot->marker.open_error = k_fail[i];
        efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.key.status);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.passwd.status);
        TEST_ASSERT_TRUE(g_rec.key.efi_status == k_fail[i]);
        TEST_ASSERT_TRUE(g_rec.passwd.efi_status == k_fail[i]);
        TEST_ASSERT_EQUAL_UINT32(0, fw.key_opens + fw.pw_opens);
        assert_tidy();
    }
    boot = boot_and_other_with_files();
    set_file(&boot->marker, nothing, 0);
    boot->marker_null = true;
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ_ERROR, g_rec.passwd.status);
    TEST_ASSERT_TRUE(g_rec.key.efi_status == EFI_DEVICE_ERROR);
    TEST_ASSERT_EQUAL_UINT32(0, fw.key_opens + fw.pw_opens);
    assert_tidy();

    /* Without the marker every other stub test asks for it once, before
     * the files; checked here once. */
    boot = boot_and_other_with_files();
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.passwd.status);
    TEST_ASSERT_EQUAL_UINT32(1, fw.marker_opens);
    assert_tidy();
}

/*
 * Review round 3, C1: the result does not depend on finding or
 * connecting volumes. The fake's LocateHandleBuffer and ConnectController
 * fail with EFI_OUT_OF_RESOURCES (the reviewed failure) and count their
 * calls; assert_tidy() requires none. The boot volume is the last of 40,
 * past any limit a search could have.
 */
static void test_stub_never_searches_for_volumes(void)
{
    size_t kn = make_key_file(g_file);
    size_t pn = make_passwd_file(g_file2, GOLDEN_LINE);

    fw_reset();
    for (uint32_t i = 0; i < FAKE_VOLS - 1u; i++) {
        if (i % 2u == 0) {
            add_other_volume_with_files(i % 4u == 0);
        } else {
            struct fake_volume *boot = fw.boot;
            add_volume(true, false);
            fw.boot = boot;
        }
    }
    struct fake_volume *last = add_volume(false, true);
    fw.boot = last;
    set_file(&last->key, g_file, kn);
    set_file(&last->passwd, g_file2, pn);
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.key.status);
    TEST_ASSERT_EQUAL_INT(0, memcmp(g_rec.key_data, g_file, kn));
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.passwd.status);
    TEST_ASSERT_EQUAL_INT(0, memcmp(g_rec.passwd_data, g_file2, pn));
    TEST_ASSERT_EQUAL_UINT32(1, fw.volumes_opened);
    TEST_ASSERT_EQUAL_UINT32(1, last->sfs_lookups);
    TEST_ASSERT_EQUAL_UINT32(0, fw.forbidden);
    assert_tidy();
}

static void test_stub_bounds_the_sizes(void)
{
    static uint8_t big[BOOT_SSH_PASSWD_FILE_MAX + 4096u];
    memset(big, 0x77, sizeof(big));

    /* One byte over each bound: nothing kept. */
    fw_reset();
    struct fake_volume *v = add_volume(true, true);
    set_file(&v->key, big, BOOT_SSH_KEY_FILE_MAX + 1u);
    set_file(&v->passwd, big, BOOT_SSH_PASSWD_FILE_MAX + 1u);
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_TOO_BIG, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_TOO_BIG, g_rec.passwd.status);
    TEST_ASSERT_TRUE(all_zero(g_rec.key_data, sizeof(g_rec.key_data)));
    TEST_ASSERT_TRUE(all_zero(g_rec.passwd_data, sizeof(g_rec.passwd_data)));
    assert_tidy();
    take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_TOO_BIG);
    take_refused(BOOT_SSH_KIND_PASSWD, BOOT_SSH_V_TOO_BIG);

    /* Far over, read in small pieces: the stub stops at the bound and the
     * bytes after the record's arrays are untouched. */
    fw_reset();
    v = add_volume(true, true);
    set_file(&v->key, big, sizeof(big));
    v->key.chunk = 5;
    set_file(&v->passwd, big, sizeof(big));
    static struct { struct boot_ssh_record r; uint8_t guard[64]; } boxed;
    memset(&boxed, 0xA5, sizeof(boxed));
    efi_ssh_load(FAKE_IMAGE, &fake_st, &boxed.r);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_TOO_BIG, boxed.r.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_TOO_BIG, boxed.r.passwd.status);
    for (size_t i = 0; i < sizeof(boxed.guard); i++) {
        TEST_ASSERT_EQUAL_UINT8(0xA5, boxed.guard[i]);
    }
    assert_tidy();

    /* Exactly the bound: kept. */
    fw_reset();
    v = add_volume(true, true);
    set_file(&v->key, big, BOOT_SSH_KEY_FILE_MAX);
    set_file(&v->passwd, big, BOOT_SSH_PASSWD_FILE_MAX);
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_KEY_FILE_MAX, g_rec.key.len);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.passwd.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_PASSWD_FILE_MAX, g_rec.passwd.len);
    assert_tidy();

    /* An empty file is kept as 0 bytes, and the kernel refuses it. */
    fw_reset();
    v = add_volume(true, true);
    set_file(&v->key, big, 0);
    efi_ssh_load(FAKE_IMAGE, &fake_st, &g_rec);
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_READ, g_rec.key.status);
    TEST_ASSERT_EQUAL_UINT32(0, g_rec.key.len);
    take_refused(BOOT_SSH_KIND_HOST_KEY, BOOT_SSH_V_SHORT);
}

/* ------------------------------------------------------------------ */
/* Stores: host_key.c and passwd.c on a boot with a record             */
/* ------------------------------------------------------------------ */

#if defined(NET_SSHD) && defined(ENABLE_BOOT_TESTS)

#include "host_key.h"
#include "lfs.h"
#include "littlefs_slm.h"
#include "passwd.h"
#include "sshd.h"
#include "sshd_test.h"
#include "uart.h"
#include "vfs.h"

static int g_saved_log2_n;

/* Is there such a file on /mnt/files? (None of these tests may make one.) */
static bool lfs_has(const char *path)
{
    const char *sub = NULL;
    struct lfs_mount *mnt =
        (struct lfs_mount *)vfs_get_mount_ctx("/mnt/files", &sub);
    if (mnt == NULL) {
        return false;
    }
    int fd = littlefs_file_open(mnt, path, LFS_O_RDONLY);
    if (fd < 0) {
        return false;
    }
    (void)littlefs_file_close(mnt, fd);
    return true;
}

static void lfs_forget(const char *path)
{
    const char *sub = NULL;
    struct lfs_mount *mnt =
        (struct lfs_mount *)vfs_get_mount_ctx("/mnt/files", &sub);
    if (mnt != NULL) {
        (void)littlefs_remove(mnt, path);
    }
}

/* Start a "boot" whose stub left this record. */
static void boot_with(const struct boot_ssh_record *r)
{
    lfs_forget("/etc/ssh/host_ed25519_key");
    lfs_forget("/etc/ssh/host_ed25519_key.pub");
    lfs_forget("/etc/passwd");
    memcpy(&slmos_boot_ssh, r, sizeof(slmos_boot_ssh));
    boot_ssh_latch_source();
    host_key_test_boot_store_reset();
    passwd_test_boot_store_reset();
}

static void assert_nothing_on_files(void)
{
    TEST_ASSERT_FALSE(lfs_has("/etc/ssh/host_ed25519_key"));
    TEST_ASSERT_FALSE(lfs_has("/etc/ssh/host_ed25519_key.pub"));
    TEST_ASSERT_FALSE(lfs_has("/etc/passwd"));
    TEST_ASSERT_FALSE(lfs_has("/etc/passwd.tmp"));
}

static void test_host_key_comes_from_the_record(void)
{
    uint8_t a[HOST_KEY_RAW_BUF_LEN], b[HOST_KEY_RAW_BUF_LEN];
    char fp[HOST_KEY_FINGERPRINT_MAX];

    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file));
    boot_with(&g_rec);
    TEST_ASSERT_TRUE(boot_ssh_active());
    TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_NONE, host_key_origin());

    host_key_boot_report();
    TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_BOOT_PARTITION, host_key_origin());
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(a));
    TEST_ASSERT_EQUAL_INT(0, memcmp(a, k_seed, 32));
    TEST_ASSERT_EQUAL_INT(0, memcmp(a + 32, k_pub, 32));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_fingerprint(a + 32, fp, sizeof(fp)));
    TEST_ASSERT_EQUAL_STRING(GOLDEN_FINGERPRINT, fp);
    /* sshd stop + start: the same key, although the record is spent. */
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(b));
    TEST_ASSERT_EQUAL_INT(0, memcmp(a, b, sizeof(a)));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_BOOT_PARTITION, host_key_origin());
    /* The private key left the record and never reached the VFS. */
    TEST_ASSERT_TRUE(all_zero(slmos_boot_ssh.key_data,
                              sizeof(slmos_boot_ssh.key_data)));
    assert_nothing_on_files();
}

static void test_host_key_missing_is_one_key_per_boot(void)
{
    uint8_t a[HOST_KEY_RAW_BUF_LEN], b[HOST_KEY_RAW_BUF_LEN], c[HOST_KEY_RAW_BUF_LEN];

    rec_empty(&g_rec);
    boot_with(&g_rec);
    host_key_boot_report();
    /* Nothing is generated just to report. */
    TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_NONE, host_key_origin());
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(a));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_THIS_BOOT, host_key_origin());
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(b));
    TEST_ASSERT_EQUAL_INT(0, memcmp(a, b, sizeof(a)));     /* stable this boot */
    assert_nothing_on_files();

    /* The next boot, again with no file: another key, and the origin
     * says so, which is what the boot log and `sshd fingerprint` print. */
    boot_with(&g_rec);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(c));
    TEST_ASSERT_TRUE(memcmp(a, c, sizeof(a)) != 0);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_THIS_BOOT, host_key_origin());
}

static void expect_key_refused(void)
{
    uint8_t a[HOST_KEY_RAW_BUF_LEN];
    boot_with(&g_rec);
    for (int i = 0; i < 2; i++) {
        memset(a, 0xEE, sizeof(a));
        TEST_ASSERT_EQUAL_INT(HOST_KEY_E_LOAD, host_key_load_or_generate(a));
        TEST_ASSERT_TRUE(all_zero(a, sizeof(a)));       /* no key, not a new one */
        TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_REFUSED, host_key_origin());
    }
    assert_nothing_on_files();
}

static void test_host_key_damaged_is_refused_not_replaced(void)
{
    /* A flipped bit. */
    rec_empty(&g_rec);
    size_t n = make_key_file(g_file);
    g_file[70] ^= 0x01;
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, n);
    expect_key_refused();

    /* Truncated. */
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file) - 9u);
    expect_key_refused();

    /* The firmware could not read it, or it was too big. */
    rec_empty(&g_rec);
    g_rec.key.status = BOOT_SSH_READ_ERROR;
    expect_key_refused();
    rec_empty(&g_rec);
    g_rec.key.status = BOOT_SSH_TOO_BIG;
    expect_key_refused();
    /* The firmware could not say whether the file is there (review C2):
     * no key is made in its place either. */
    rec_empty(&g_rec);
    g_rec.key.status = BOOT_SSH_UNDETERMINED;
    g_rec.key.efi_status = EFI_DEVICE_ERROR;
    expect_key_refused();
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_UNDETERMINED, slmos_boot_ssh.key.verdict);
    /* An install of the two files that was not finished (review round 3,
     * C4): no key is made in its place, and sshd does not start. */
    rec_empty(&g_rec);
    g_rec.key.status = BOOT_SSH_PARTIAL;
    expect_key_refused();
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_PARTIAL, slmos_boot_ssh.key.verdict);

    /* A whole, correctly summed file whose public half belongs to another
     * private half. */
    uint8_t pair[64];
    memcpy(pair, k_seed, 32);
    memcpy(pair + 32, k_pub, 32);
    pair[40] ^= 0x80;
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file,
            make_file(g_file, BOOT_SSH_KIND_HOST_KEY, pair, sizeof(pair)));
    expect_key_refused();
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_CONTENT, slmos_boot_ssh.key.verdict);
}

static void test_host_key_regenerate_lasts_this_boot(void)
{
    uint8_t a[HOST_KEY_RAW_BUF_LEN], b[HOST_KEY_RAW_BUF_LEN];

    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file));
    boot_with(&g_rec);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_regenerate(a));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_THIS_BOOT, host_key_origin());
    TEST_ASSERT_TRUE(memcmp(a, k_seed, 32) != 0);
    /* The boot partition's key does not come back on this boot. */
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(b));
    TEST_ASSERT_EQUAL_INT(0, memcmp(a, b, sizeof(a)));
    assert_nothing_on_files();

    /* The console override for a refused file: a key for this boot. */
    rec_empty(&g_rec);
    g_rec.key.status = BOOT_SSH_READ_ERROR;
    boot_with(&g_rec);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_E_LOAD, host_key_load_or_generate(a));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_regenerate(a));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(b));
    TEST_ASSERT_EQUAL_INT(0, memcmp(a, b, sizeof(a)));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_THIS_BOOT, host_key_origin());
}

/* Review C9: the boot report runs on the autostart path while a telnet
 * shell may run `sshd start` or `sshd regenerate-host-key`. Every step
 * that reads or writes the store's key runs under its lock, and the lock
 * is free again afterwards. */
static unsigned g_store_entries;
static unsigned g_store_unlocked;
static void store_hook(void)
{
    g_store_entries++;
    if (!host_key_test_boot_lock_is_held()) {
        g_store_unlocked++;
    }
}

static void test_host_key_store_runs_under_its_lock(void)
{
    uint8_t a[HOST_KEY_RAW_BUF_LEN];

    g_store_entries = 0;
    g_store_unlocked = 0;
    host_key_test_boot_store_hook = store_hook;

    /* A key on the boot partition: report, load, regenerate, load. */
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file));
    boot_with(&g_rec);
    host_key_boot_report();
    (void)host_key_load_or_generate(a);
    (void)host_key_regenerate(a);
    (void)host_key_load_or_generate(a);
    /* No file: the load makes the key. */
    rec_empty(&g_rec);
    boot_with(&g_rec);
    (void)host_key_load_or_generate(a);
    /* A refused file. */
    rec_empty(&g_rec);
    g_rec.key.status = BOOT_SSH_READ_ERROR;
    boot_with(&g_rec);
    (void)host_key_load_or_generate(a);
    (void)host_key_regenerate(a);

    host_key_test_boot_store_hook = NULL;
    /* 7 takes (one per call above) and 3 makes. */
    TEST_ASSERT_EQUAL_UINT32(10, g_store_entries);
    TEST_ASSERT_EQUAL_UINT32(0, g_store_unlocked);
    TEST_ASSERT_FALSE(host_key_test_boot_lock_is_held());
}

/* Review round 4, C9: the store's lock is released before the daemon has
 * the key, so `sshd regenerate-host-key` from another shell can run
 * between the two. sshd.c counts invalidations (g_hostkey_gen, #1918): a
 * key read before one is neither cached nor published. Shown at both
 * places where the other shell can come in, with the boot partition's key
 * as the one that must not come back. */
#define C9_PORT 2399u
static uint8_t g_c9_new[HOST_KEY_RAW_BUF_LEN];
static int g_c9_rc;
static unsigned g_c9_runs;
static void c9_regenerate(void)     /* sshd_shell.c do_regenerate() */
{
    if (g_c9_runs++ == 0u) {
        g_c9_rc = host_key_regenerate(g_c9_new);
        (void)sshd_stop();
        sshd_invalidate_hostkey();
    }
}

static void c9_run(bool at_cache)
{
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_HOST_KEY, g_file, make_key_file(g_file));
    boot_with(&g_rec);
    (void)sshd_stop();
    sshd_invalidate_hostkey();
    g_c9_runs = 0;
    g_c9_rc = -99;
    memset(g_c9_new, 0, sizeof(g_c9_new));

    if (at_cache) {
        sshd_test_before_cache(c9_regenerate);
    } else {
        sshd_test_before_publish(c9_regenerate);
    }
    const int rc = sshd_start(C9_PORT);
    sshd_test_before_cache(NULL);
    sshd_test_before_publish(NULL);
    const bool listening = sshd_listening();
    const uint8_t *pub = sshd_internal_public_key();
    const bool cached = pub != NULL;
    /* What the next start loads. */
    const int load = sshd_test_load_hostkey();
    pub = sshd_internal_public_key();
    const bool is_new = pub != NULL &&
                        memcmp(pub, g_c9_new + HOST_KEY_PRIV_LEN, HOST_KEY_PUB_LEN) == 0;
    const bool is_old = pub != NULL && memcmp(pub, k_pub, HOST_KEY_PUB_LEN) == 0;
    (void)sshd_stop();
    sshd_invalidate_hostkey();
    secure_zero(g_c9_new, sizeof(g_c9_new));

    uart_printf("  regenerate %s: start rc=%d, listening=%d, key cached=%d; "
                "next load rc=%d, new key=%d, boot partition's key=%d\n",
                at_cache ? "before the cache takes the key"
                         : "before the context is published",
                rc, listening, cached, load, is_new, is_old);
    TEST_ASSERT_EQUAL_UINT32(1, g_c9_runs);
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, g_c9_rc);
    TEST_ASSERT_TRUE_MESSAGE(rc == SSHD_E_NO_HOSTKEY,
        "sshd started with a host key that had been replaced");
    TEST_ASSERT_FALSE(listening);
    TEST_ASSERT_FALSE_MESSAGE(cached, "the replaced host key stayed cached");
    TEST_ASSERT_EQUAL_INT(SSHD_OK, load);
    TEST_ASSERT_TRUE_MESSAGE(is_new, "the next start does not get the new key");
    TEST_ASSERT_FALSE(is_old);
}

static void test_host_key_regenerated_during_start_is_not_used(void)
{
    c9_run(true);
    if (!Unity.current_test_failed) {
        c9_run(false);
    }
    sshd_test_before_cache(NULL);
    sshd_test_before_publish(NULL);
}

static void test_users_come_from_the_record(void)
{
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file,
            make_passwd_file(g_file, "# lab users\n\n" GOLDEN_LINE));
    boot_with(&g_rec);
    passwd_boot_report();
    TEST_ASSERT_TRUE(passwd_changes_last_until_reboot());
    TEST_ASSERT_TRUE(passwd_any_users());
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_WRONG, passwd_verify(GOLDEN_USER, "golden-pW"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, passwd_verify("nobody", "x"));
    TEST_ASSERT_TRUE(all_zero(slmos_boot_ssh.passwd_data,
                              sizeof(slmos_boot_ssh.passwd_data)));
    assert_nothing_on_files();
}

static void test_users_run_time_changes_stay_in_memory(void)
{
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file,
            make_passwd_file(g_file, GOLDEN_LINE));
    boot_with(&g_rec);

    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_adduser("second", "pw-two"));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("second", "pw-two"));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_EXISTS, passwd_adduser("second", "x"));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_set(GOLDEN_USER, "changed"));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify(GOLDEN_USER, "changed"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_WRONG, passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_deluser("second"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, passwd_verify("second", "pw-two"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_LAST_USER, passwd_deluser(GOLDEN_USER));
    assert_nothing_on_files();

    /* "Reboot" with the same boot partition: the file's users are back
     * and the run-time changes are gone. */
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file,
            make_passwd_file(g_file, GOLDEN_LINE));
    boot_with(&g_rec);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_WRONG, passwd_verify(GOLDEN_USER, "changed"));
}

static void test_users_missing_file(void)
{
    rec_empty(&g_rec);
    boot_with(&g_rec);
    passwd_boot_report();
    TEST_ASSERT_FALSE(passwd_any_users());
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_adduser("first", "pw"));
    TEST_ASSERT_TRUE(passwd_any_users());
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("first", "pw"));
    assert_nothing_on_files();
}

static void expect_users_refused(void)
{
    boot_with(&g_rec);
    passwd_boot_report();
    TEST_ASSERT_FALSE(passwd_any_users());
    /* Not even the intact lines of a damaged file are used. */
    TEST_ASSERT_EQUAL_INT(PASSWD_E_REFUSED,
                          passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD));
    /* And it is not replaced by a list of one. */
    TEST_ASSERT_EQUAL_INT(PASSWD_E_REFUSED, passwd_adduser("intruder", "pw"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_REFUSED, passwd_set(GOLDEN_USER, "pw"));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_REFUSED, passwd_deluser(GOLDEN_USER));
    TEST_ASSERT_FALSE(passwd_any_users());
    TEST_ASSERT_EQUAL_INT(PASSWD_E_REFUSED, passwd_verify("intruder", "pw"));
    assert_nothing_on_files();
}

static void users_file(const char *text)
{
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file, make_passwd_file(g_file, text));
}

static void test_users_damaged_is_refused_not_half_used(void)
{
    /* A flipped bit in the second line: the first line is intact. */
    rec_empty(&g_rec);
    size_t n = make_passwd_file(g_file, GOLDEN_LINE
        "other:$scrypt$N=4,r=8,p=1$AAECAwQFBgcICQoLDA0ODw$"
        "ZLW1hQzWlFXgL+rP77Ye2f2vXvQ0igfD9NciQU65FSw:0:/\n");
    g_file[n - 20u] ^= 0x02;
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file, n);
    expect_users_refused();

    /* Cut at the line boundary: one whole, valid line is left. */
    rec_empty(&g_rec);
    n = make_passwd_file(g_file, GOLDEN_LINE GOLDEN_LINE);
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file, n - strlen(GOLDEN_LINE));
    expect_users_refused();

    rec_empty(&g_rec);
    g_rec.passwd.status = BOOT_SSH_READ_ERROR;
    expect_users_refused();
    rec_empty(&g_rec);
    g_rec.passwd.status = BOOT_SSH_TOO_BIG;
    expect_users_refused();
    /* The firmware could not say whether the file is there (review C2):
     * not "no users yet", which would let adduser start a new list. */
    rec_empty(&g_rec);
    g_rec.passwd.status = BOOT_SSH_UNDETERMINED;
    g_rec.passwd.efi_status = EFI_DEVICE_ERROR;
    expect_users_refused();
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_UNDETERMINED, slmos_boot_ssh.passwd.verdict);
    /* An install that was not finished (review round 3, C4): the same. */
    rec_empty(&g_rec);
    g_rec.passwd.status = BOOT_SSH_PARTIAL;
    expect_users_refused();
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_PARTIAL, slmos_boot_ssh.passwd.verdict);
}

/* Review C8: nothing of a salt or hash stays where it is no longer needed.
 * The content check parses every line into a scratch area; a shorter list
 * (deluser) must not leave the removed entry behind its new end. */
static void test_users_check_and_shrink_leave_no_copy(void)
{
    /* Accepted file: the scratch held both parsed entries. */
    rec_empty(&g_rec);
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file,
            make_passwd_file(g_file, GOLDEN_LINE
                "other:$scrypt$N=4,r=8,p=1$AAECAwQFBgcICQoLDA0ODw$"
                "ZLW1hQzWlFXgL+rP77Ye2f2vXvQ0igfD9NciQU65FSw:0:/\n"));
    boot_with(&g_rec);
    passwd_boot_report();
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD));
    TEST_ASSERT_TRUE(passwd_test_boot_scratch_is_zero());
    TEST_ASSERT_TRUE(passwd_test_boot_store_tail_is_zero());

    /* Refused on its second line: the first line was parsed before. */
    users_file(GOLDEN_LINE "not a passwd line\n");
    boot_with(&g_rec);
    passwd_boot_report();
    TEST_ASSERT_EQUAL_INT(PASSWD_E_REFUSED,
                          passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD));
    TEST_ASSERT_TRUE(passwd_test_boot_scratch_is_zero());
    TEST_ASSERT_TRUE(passwd_test_boot_store_tail_is_zero());

    /* A list that grows and then shrinks. */
    users_file(GOLDEN_LINE);
    boot_with(&g_rec);
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_adduser("second", "pw-two"));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_adduser("third", "pw-three"));
    TEST_ASSERT_TRUE(passwd_test_boot_store_tail_is_zero());
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_deluser("third"));
    TEST_ASSERT_TRUE(passwd_test_boot_store_tail_is_zero());
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_deluser("second"));
    TEST_ASSERT_TRUE(passwd_test_boot_store_tail_is_zero());
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD));
    TEST_ASSERT_EQUAL_INT(PASSWD_E_NOT_FOUND, passwd_verify("second", "pw-two"));
}

static void test_users_bad_content_is_refused(void)
{
    /* Each file is whole and correctly summed; the content is wrong. */
    users_file(GOLDEN_LINE "not a passwd line\n");
    expect_users_refused();
    TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_CONTENT, slmos_boot_ssh.passwd.verdict);
    /* The same name twice. */
    users_file(GOLDEN_LINE GOLDEN_LINE);
    expect_users_refused();
    /* A cost this kernel never accepts: the user could not log in. */
    users_file("tester:$scrypt$N=16,r=8,p=1$AAECAwQFBgcICQoLDA0ODw$"
               "ZLW1hQzWlFXgL+rP77Ye2f2vXvQ0igfD9NciQU65FSw:0:/\n");
    expect_users_refused();
    users_file("tester:$scrypt$N=0,r=8,p=1$AAECAwQFBgcICQoLDA0ODw$"
               "ZLW1hQzWlFXgL+rP77Ye2f2vXvQ0igfD9NciQU65FSw:0:/\n");
    expect_users_refused();
    /* r and p other than the ones this kernel hashes with: a huge r
     * would pass a "> 0" check and then fail every login. */
    users_file("tester:$scrypt$N=4,r=16,p=1$AAECAwQFBgcICQoLDA0ODw$"
               "ZLW1hQzWlFXgL+rP77Ye2f2vXvQ0igfD9NciQU65FSw:0:/\n");
    expect_users_refused();
    users_file("tester:$scrypt$N=4,r=8,p=2$AAECAwQFBgcICQoLDA0ODw$"
               "ZLW1hQzWlFXgL+rP77Ye2f2vXvQ0igfD9NciQU65FSw:0:/\n");
    expect_users_refused();
    /* A short hash. */
    users_file("tester:$scrypt$N=4,r=8,p=1$AAECAwQFBgcICQoLDA0ODw$ZLW1hQ:0:/\n");
    expect_users_refused();
    /* A NUL inside the text, which would hide the lines after it. */
    rec_empty(&g_rec);
    static const char with_nul[] = GOLDEN_LINE "\0" GOLDEN_LINE;
    rec_put(&g_rec, BOOT_SSH_KIND_PASSWD, g_file,
            make_file(g_file, BOOT_SSH_KIND_PASSWD, with_nul, sizeof(with_nul) - 1u));
    expect_users_refused();
    /* Only comments: whole and valid, and no users. */
    users_file("# nobody yet\n");
    boot_with(&g_rec);
    TEST_ASSERT_FALSE(passwd_any_users());
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_adduser("first", "pw"));
}

/* The cost part of a line has one spelling, "N=<n>,r=<n>,p=<n>", the one
 * scripts/slmos-ssh-state.py also holds (review C5; the same cases are in
 * scripts/tests/test-slmos-ssh-state.sh). Each file is whole and correctly
 * summed, with a real salt and hash. */
#define COST_TAIL   "$AAECAwQFBgcICQoLDA0ODw$" \
                    "ZLW1hQzWlFXgL+rP77Ye2f2vXvQ0igfD9NciQU65FSw:0:/\n"
static void test_users_cost_grammar_is_strict(void)
{
    static const char *const bad[] = {
        "tester:$scrypt$N=15r=8p=1" COST_TAIL,              /* no separators */
        "tester:$scrypt$N=4294967311,r=8,p=1" COST_TAIL,    /* wrapped to 15 */
        "tester:$scrypt$N=4,N=4,r=8,p=1" COST_TAIL,         /* a field twice */
        "tester:$scrypt$N=4,r=8,p=1,x=1" COST_TAIL,         /* unknown field */
        "tester:$scrypt$N=4,,r=8,p=1" COST_TAIL,            /* empty field */
        "tester:$scrypt$r=8,N=4,p=1" COST_TAIL,             /* another order */
        "tester:$scrypt$N=4,r=8,p=1," COST_TAIL,            /* trailing comma */
        "tester:$scrypt$N=4,r=8" COST_TAIL,                 /* a field missing */
        "tester:$scrypt$N=,r=8,p=1" COST_TAIL,              /* no digits */
        "tester:$scrypt$N=0004,r=8,p=1" COST_TAIL,          /* over 3 digits */
        "tester:$scrypt$N=4,r=8,p=4294967297" COST_TAIL,    /* wrapped to 1 */
        /* Review round 3, C6: one spelling per value, no leading zero. */
        "tester:$scrypt$N=04,r=8,p=1" COST_TAIL,
        "tester:$scrypt$N=015,r=8,p=1" COST_TAIL,
        "tester:$scrypt$N=15,r=08,p=1" COST_TAIL,
        "tester:$scrypt$N=15,r=008,p=1" COST_TAIL,
        "tester:$scrypt$N=15,r=8,p=01" COST_TAIL,
        "tester:$scrypt$N=15,r=8,p=001" COST_TAIL,
        "tester:$scrypt$N=00,r=8,p=1" COST_TAIL,
        /* In the one spelling, but not a cost the kernel runs. */
        "tester:$scrypt$N=0,r=8,p=1" COST_TAIL,
        "tester:$scrypt$N=16,r=8,p=1" COST_TAIL,
        "tester:$scrypt$N=15,r=1,p=1" COST_TAIL,
        "tester:$scrypt$N=15,r=8,p=2" COST_TAIL,
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        users_file(bad[i]);
        expect_users_refused();
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_CONTENT, slmos_boot_ssh.passwd.verdict);
    }
    /* The one spelling is taken, and so is the highest cost allowed. */
    users_file("tester:$scrypt$N=4,r=8,p=1" COST_TAIL);
    boot_with(&g_rec);
    TEST_ASSERT_TRUE(passwd_any_users());
    users_file("tester:$scrypt$N=15,r=8,p=1" COST_TAIL);
    boot_with(&g_rec);
    TEST_ASSERT_TRUE(passwd_any_users());
}

/* Review round 2, C6: one user-name grammar, in bytes, here and in
 * scripts/slmos-ssh-state.py (the same names are in
 * scripts/tests/test-slmos-ssh-state.sh): 1 to 32 bytes, no ':', no
 * control character, not starting with '#'; bytes 0x80 to 0xFF allowed. */
static void test_users_name_grammar_matches_the_host_tool(void)
{
    static char line[512];
    static const char *const good[] = {
        "a",
        "user.name_1-x",
        "J\xC3\xBCrgen",                            /* UTF-8, 7 bytes */
        "caf\xE9",                                  /* Latin-1, not UTF-8 */
        "with space",
        "x#y",                                      /* '#' after the start */
        "abcdefghijklmnopqrstuvwxyz012345",         /* 32 bytes */
        "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9"
        "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9",
                                                    /* 16 characters, 32 bytes */
    };
    static const char *const bad[] = {
        "",                                         /* empty */
        "tab\there",
        "bell\x07",
        "cr\r",
        "del\x7F",
        "\x1B[31mred",                              /* an escape sequence */
        "abcdefghijklmnopqrstuvwxyz0123456",        /* 33 bytes */
        "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9"
        "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9x",
                                                    /* 16 characters, 33 bytes */
    };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        size_t n = strlen(good[i]);
        memcpy(line, good[i], n);
        memcpy(line + n, ":$scrypt$N=4,r=8,p=1" COST_TAIL,
               sizeof(":$scrypt$N=4,r=8,p=1" COST_TAIL));
        users_file(line);
        boot_with(&g_rec);
        TEST_ASSERT_TRUE(passwd_any_users());
        /* The name is compared byte for byte, and its user can log in. */
        TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify(good[i], GOLDEN_PASSWORD));
    }
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        size_t n = strlen(bad[i]);
        memcpy(line, bad[i], n);
        memcpy(line + n, ":$scrypt$N=4,r=8,p=1" COST_TAIL,
               sizeof(":$scrypt$N=4,r=8,p=1" COST_TAIL));
        users_file(line);
        expect_users_refused();
        TEST_ASSERT_EQUAL_UINT32(BOOT_SSH_V_CONTENT, slmos_boot_ssh.passwd.verdict);
    }
}

/* Review round 2, C4: the copies of the user file that a login check, an
 * enumeration and a change make in their own stack frames (the file
 * text, parsed entries, the derived hash, the new file, the base64 text
 * of a salt and hash) are wiped on every way out. A frame cannot be read
 * after its function returned, so each wipe reports to the witness
 * (wipe_witness.h): the number of wipes on each path is the number of
 * areas that path used, and no byte reported was non-zero. */
static void test_users_stack_copies_are_wiped_on_every_path(void)
{
    uint32_t dirty = wipe_witness_dirty();
    uint32_t c;

#define WIPES_FOR(expr, expect_rc, wipes)                                   \
    do {                                                                    \
        c = wipe_witness_calls();                                           \
        TEST_ASSERT_EQUAL_INT((expect_rc), (expr));                         \
        TEST_ASSERT_TRUE_MESSAGE(wipe_witness_calls() == c + (wipes),       \
                                 "wipe count after " #expr);                \
    } while (0)

    users_file(GOLDEN_LINE);
    boot_with(&g_rec);
    passwd_boot_report();           /* the one-time take is not counted */

    /* Enumeration: the file text, and the walk's parsed entry. */
    WIPES_FOR(passwd_any_users() ? 1 : 0, 1, 2u);
    /* A login check: its scratch (text, entry, derived hash) and the
     * walk's entry, whether the password is right, wrong, or the user
     * is not there (the early return before the hash). */
    WIPES_FOR(passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD), PASSWD_OK, 2u);
    WIPES_FOR(passwd_verify(GOLDEN_USER, "wrong"), PASSWD_E_WRONG, 2u);
    WIPES_FOR(passwd_verify("nobody", GOLDEN_PASSWORD), PASSWD_E_NOT_FOUND, 2u);
    /* A change: the new entry, the old and new file, the walk's entry,
     * and the base64 text of each line written (2 lines here). */
    WIPES_FOR(passwd_adduser("second", "pw-two"), PASSWD_OK, 5u);
    /* A name that is there already: refused after 2 lines were kept. */
    WIPES_FOR(passwd_adduser("second", "pw-two"), PASSWD_E_EXISTS, 5u);
    /* passwd: one line kept, one replaced. */
    WIPES_FOR(passwd_set("second", "pw-new"), PASSWD_OK, 5u);
    /* deluser has no new entry: old and new file, the walk, 1 line kept. */
    WIPES_FOR(passwd_deluser("second"), PASSWD_OK, 3u);
    /* Not there: the same areas were used before the refusal. */
    WIPES_FOR(passwd_deluser("second"), PASSWD_E_NOT_FOUND, 3u);
    /* The last user: nothing is written, and the old file was read. */
    WIPES_FOR(passwd_deluser(GOLDEN_USER), PASSWD_E_LAST_USER, 2u);
    /* The hash cannot be derived (a cost this build never makes): the new
     * entry already holds its salt, and it is the one area used. Since
     * round 5 (C8) the store wipes the entry on the paths above, so this
     * is the only path on which adduser and passwd wipe it themselves. */
    int quick_log2_n = passwd_test_log2_n;
    passwd_test_log2_n = PASSWD_SCRYPT_LOG2_N + 1;
    c = wipe_witness_calls();
    int add_rc = passwd_adduser("third", "pw-three");
    uint32_t add_wipes = wipe_witness_calls() - c;
    c = wipe_witness_calls();
    int set_rc = passwd_set(GOLDEN_USER, "pw-new");
    uint32_t set_wipes = wipe_witness_calls() - c;
    passwd_test_log2_n = quick_log2_n;      /* before any assert can leave */
    TEST_ASSERT_EQUAL_INT(PASSWD_E_COST, add_rc);
    TEST_ASSERT_EQUAL_INT(PASSWD_E_COST, set_rc);
    TEST_ASSERT_TRUE_MESSAGE(add_wipes == 1u,
                             "wipe count after adduser with no hash");
    TEST_ASSERT_TRUE_MESSAGE(set_wipes == 1u,
                             "wipe count after passwd with no hash");

    /* A refused file: each call leaves at its first return. */
    users_file(GOLDEN_LINE "not a passwd line\n");
    boot_with(&g_rec);
    passwd_boot_report();
    WIPES_FOR(passwd_any_users() ? 1 : 0, 0, 1u);
    WIPES_FOR(passwd_verify(GOLDEN_USER, GOLDEN_PASSWORD), PASSWD_E_REFUSED, 1u);
    WIPES_FOR(passwd_adduser("x", "pw"), PASSWD_E_REFUSED, 2u);
    WIPES_FOR(passwd_deluser(GOLDEN_USER), PASSWD_E_REFUSED, 1u);
#undef WIPES_FOR

    TEST_ASSERT_EQUAL_UINT32(dirty, wipe_witness_dirty());
}

static void test_files_store_is_untouched_without_the_stub(void)
{
    uint8_t a[HOST_KEY_RAW_BUF_LEN], b[HOST_KEY_RAW_BUF_LEN];

    /* The record of a boot without the stub: Pi 5, direct QEMU. */
    memcpy(&slmos_boot_ssh, &g_live, sizeof(slmos_boot_ssh));
    boot_ssh_latch_source();
    host_key_test_boot_store_reset();
    passwd_test_boot_store_reset();
    TEST_ASSERT_FALSE(boot_ssh_active());
    TEST_ASSERT_FALSE(passwd_changes_last_until_reboot());
    TEST_ASSERT_EQUAL_INT(HOST_KEY_ORIGIN_FILES, host_key_origin());
    if (vfs_get_mount_ctx("/mnt/files", &(const char *){ NULL }) == NULL) {
        TEST_IGNORE_MESSAGE("/mnt/files not mounted on this target");
    }
    lfs_forget("/etc/ssh/host_ed25519_key");
    lfs_forget("/etc/passwd");
    /* The key is generated once, saved, and read back: as before #1400. */
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(a));
    TEST_ASSERT_TRUE(lfs_has("/etc/ssh/host_ed25519_key"));
    TEST_ASSERT_EQUAL_INT(HOST_KEY_OK, host_key_load_or_generate(b));
    TEST_ASSERT_EQUAL_INT(0, memcmp(a, b, sizeof(a)));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_adduser("filesuser", "pw"));
    TEST_ASSERT_TRUE(lfs_has("/etc/passwd"));
    TEST_ASSERT_EQUAL_INT(PASSWD_OK, passwd_verify("filesuser", "pw"));
    lfs_forget("/etc/passwd");
}

#endif /* NET_SSHD */

int test_suite_boot_ssh(void)
{
    UnityBegin("test_boot_ssh.c");
    memcpy(&g_live, &slmos_boot_ssh, sizeof(g_live));

    RUN_TEST(test_live_record_is_the_boots_and_in_data);

    RUN_TEST(test_envelope_accepts_good_files);
    RUN_TEST(test_envelope_matches_the_host_tool);
    RUN_TEST(test_envelope_refuses_every_truncation);
    RUN_TEST(test_envelope_refuses_a_longer_file);
    RUN_TEST(test_envelope_refuses_every_bit_flip);
    RUN_TEST(test_envelope_refuses_the_other_kind);
    RUN_TEST(test_envelope_bounds_the_payload);
    RUN_TEST(test_envelope_wipes_its_hash_context);

    RUN_TEST(test_active_is_latched_not_read_from_the_record);
    RUN_TEST(test_take_hands_over_once_and_wipes);
    RUN_TEST(test_take_refuses_what_the_stub_could_not_read);
    RUN_TEST(test_take_refuses_bad_files_and_bad_lengths);
    RUN_TEST(test_take_without_the_stub);
    RUN_TEST(test_wipe_leaves_nothing_to_take);
    RUN_TEST(test_loaded_copy_check_counts_what_is_left);

    RUN_TEST(test_stub_delivers_both_files);
    RUN_TEST(test_stub_reads_in_short_pieces);
    RUN_TEST(test_stub_no_directory_is_absent);
    RUN_TEST(test_stub_one_file_missing);
    RUN_TEST(test_stub_reads_only_the_boot_volume);
    RUN_TEST(test_stub_clear_then_boot_reads_no_other_volume);
    RUN_TEST(test_stub_read_error_is_recorded_and_wiped);
    RUN_TEST(test_stub_no_fallback_to_another_volume);
    RUN_TEST(test_stub_directory_or_file_failure_is_refused);
    RUN_TEST(test_stub_loaded_image_failure_is_not_absent);
    RUN_TEST(test_stub_boot_volume_failure_is_not_absent);
    RUN_TEST(test_stub_install_marker_refuses_both);
    RUN_TEST(test_stub_never_searches_for_volumes);
    RUN_TEST(test_stub_bounds_the_sizes);

#if defined(NET_SSHD) && defined(ENABLE_BOOT_TESTS)
    g_saved_log2_n = passwd_test_log2_n;
    passwd_test_log2_n = 4;     /* quick hashes under TCG */
    RUN_TEST(test_host_key_comes_from_the_record);
    RUN_TEST(test_host_key_missing_is_one_key_per_boot);
    RUN_TEST(test_host_key_damaged_is_refused_not_replaced);
    RUN_TEST(test_host_key_regenerate_lasts_this_boot);
    RUN_TEST(test_host_key_store_runs_under_its_lock);
    RUN_TEST(test_host_key_regenerated_during_start_is_not_used);
    RUN_TEST(test_users_come_from_the_record);
    RUN_TEST(test_users_run_time_changes_stay_in_memory);
    RUN_TEST(test_users_missing_file);
    RUN_TEST(test_users_damaged_is_refused_not_half_used);
    RUN_TEST(test_users_check_and_shrink_leave_no_copy);
    RUN_TEST(test_users_bad_content_is_refused);
    RUN_TEST(test_users_cost_grammar_is_strict);
    RUN_TEST(test_users_name_grammar_matches_the_host_tool);
    RUN_TEST(test_users_stack_copies_are_wiped_on_every_path);
    /* Back to the boot's own record, then the /mnt/files path as it was. */
    RUN_TEST(test_files_store_is_untouched_without_the_stub);
    passwd_test_log2_n = g_saved_log2_n;
#endif

    memcpy(&slmos_boot_ssh, &g_live, sizeof(slmos_boot_ssh));
    boot_ssh_latch_source();
#if defined(NET_SSHD) && defined(ENABLE_BOOT_TESTS)
    host_key_test_boot_store_reset();
    passwd_test_boot_store_reset();
#endif
    return UnityEnd();
}
