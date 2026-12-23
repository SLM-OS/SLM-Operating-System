/*
 * test_wolf_aes_gcm.c - AES-GCM known-answer tests for the vendored
 * wolfCrypt, as built for sshd (#1559).
 *
 * AES-256-GCM / AES-128-GCM are the SSH ciphers (docs/security.md). The
 * build selects the cache-line-touching table lookups
 * (WOLFSSL_AES_TOUCH_LINES, user_settings.h), which replace every table
 * read in the cipher and the key schedule, so these vectors check that the
 * hardened code still computes AES-GCM. Vectors: NIST GCM spec ("The
 * Galois/Counter Mode of Operation", McGrew and Viega), test cases 2, 4,
 * 14 and 16, cross-checked against an independent implementation.
 *
 * test_aes_gcm_throughput is a measurement, not a check: it prints the
 * encrypt rate of a 256 KiB buffer for comparing builds.
 *
 * Gated on NET_SSHD, like the other wolfCrypt suites.
 */

#if defined(NET_SSHD)

#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/wolfcrypt/aes.h>
#include <wolfssl/wolfcrypt/error-crypt.h>

#include "timer.h"
#include "uart.h"
#include "unity.h"
#include "wolf_heap.h"

#include <stdint.h>
#include <string.h>

struct gcm_vector {
    const char *name;
    const uint8_t *key;
    uint32_t key_len;
    const uint8_t *iv;      /* 12 bytes */
    const uint8_t *aad;
    uint32_t aad_len;
    const uint8_t *pt;
    const uint8_t *ct;
    uint32_t len;
    const uint8_t *tag;     /* 16 bytes */
};

static const uint8_t k_zero32[32];
static const uint8_t k_zero16[16];
static const uint8_t iv_zero[12];

static const uint8_t k_tc4[16] = {
    0xfe, 0xff, 0xe9, 0x92, 0x86, 0x65, 0x73, 0x1c,
    0x6d, 0x6a, 0x8f, 0x94, 0x67, 0x30, 0x83, 0x08,
};
static const uint8_t k_tc16[32] = {
    0xfe, 0xff, 0xe9, 0x92, 0x86, 0x65, 0x73, 0x1c,
    0x6d, 0x6a, 0x8f, 0x94, 0x67, 0x30, 0x83, 0x08,
    0xfe, 0xff, 0xe9, 0x92, 0x86, 0x65, 0x73, 0x1c,
    0x6d, 0x6a, 0x8f, 0x94, 0x67, 0x30, 0x83, 0x08,
};
static const uint8_t iv_tc4[12] = {
    0xca, 0xfe, 0xba, 0xbe, 0xfa, 0xce, 0xdb, 0xad,
    0xde, 0xca, 0xf8, 0x88,
};
static const uint8_t aad_tc4[20] = {
    0xfe, 0xed, 0xfa, 0xce, 0xde, 0xad, 0xbe, 0xef,
    0xfe, 0xed, 0xfa, 0xce, 0xde, 0xad, 0xbe, 0xef,
    0xab, 0xad, 0xda, 0xd2,
};
static const uint8_t pt_tc4[60] = {
    0xd9, 0x31, 0x32, 0x25, 0xf8, 0x84, 0x06, 0xe5,
    0xa5, 0x59, 0x09, 0xc5, 0xaf, 0xf5, 0x26, 0x9a,
    0x86, 0xa7, 0xa9, 0x53, 0x15, 0x34, 0xf7, 0xda,
    0x2e, 0x4c, 0x30, 0x3d, 0x8a, 0x31, 0x8a, 0x72,
    0x1c, 0x3c, 0x0c, 0x95, 0x95, 0x68, 0x09, 0x53,
    0x2f, 0xcf, 0x0e, 0x24, 0x49, 0xa6, 0xb5, 0x25,
    0xb1, 0x6a, 0xed, 0xf5, 0xaa, 0x0d, 0xe6, 0x57,
    0xba, 0x63, 0x7b, 0x39,
};

static const uint8_t ct_tc2[16] = {
    0x03, 0x88, 0xda, 0xce, 0x60, 0xb6, 0xa3, 0x92,
    0xf3, 0x28, 0xc2, 0xb9, 0x71, 0xb2, 0xfe, 0x78,
};
static const uint8_t tag_tc2[16] = {
    0xab, 0x6e, 0x47, 0xd4, 0x2c, 0xec, 0x13, 0xbd,
    0xf5, 0x3a, 0x67, 0xb2, 0x12, 0x57, 0xbd, 0xdf,
};
static const uint8_t ct_tc4[60] = {
    0x42, 0x83, 0x1e, 0xc2, 0x21, 0x77, 0x74, 0x24,
    0x4b, 0x72, 0x21, 0xb7, 0x84, 0xd0, 0xd4, 0x9c,
    0xe3, 0xaa, 0x21, 0x2f, 0x2c, 0x02, 0xa4, 0xe0,
    0x35, 0xc1, 0x7e, 0x23, 0x29, 0xac, 0xa1, 0x2e,
    0x21, 0xd5, 0x14, 0xb2, 0x54, 0x66, 0x93, 0x1c,
    0x7d, 0x8f, 0x6a, 0x5a, 0xac, 0x84, 0xaa, 0x05,
    0x1b, 0xa3, 0x0b, 0x39, 0x6a, 0x0a, 0xac, 0x97,
    0x3d, 0x58, 0xe0, 0x91,
};
static const uint8_t tag_tc4[16] = {
    0x5b, 0xc9, 0x4f, 0xbc, 0x32, 0x21, 0xa5, 0xdb,
    0x94, 0xfa, 0xe9, 0x5a, 0xe7, 0x12, 0x1a, 0x47,
};
static const uint8_t ct_tc14[16] = {
    0xce, 0xa7, 0x40, 0x3d, 0x4d, 0x60, 0x6b, 0x6e,
    0x07, 0x4e, 0xc5, 0xd3, 0xba, 0xf3, 0x9d, 0x18,
};
static const uint8_t tag_tc14[16] = {
    0xd0, 0xd1, 0xc8, 0xa7, 0x99, 0x99, 0x6b, 0xf0,
    0x26, 0x5b, 0x98, 0xb5, 0xd4, 0x8a, 0xb9, 0x19,
};
static const uint8_t ct_tc16[60] = {
    0x52, 0x2d, 0xc1, 0xf0, 0x99, 0x56, 0x7d, 0x07,
    0xf4, 0x7f, 0x37, 0xa3, 0x2a, 0x84, 0x42, 0x7d,
    0x64, 0x3a, 0x8c, 0xdc, 0xbf, 0xe5, 0xc0, 0xc9,
    0x75, 0x98, 0xa2, 0xbd, 0x25, 0x55, 0xd1, 0xaa,
    0x8c, 0xb0, 0x8e, 0x48, 0x59, 0x0d, 0xbb, 0x3d,
    0xa7, 0xb0, 0x8b, 0x10, 0x56, 0x82, 0x88, 0x38,
    0xc5, 0xf6, 0x1e, 0x63, 0x93, 0xba, 0x7a, 0x0a,
    0xbc, 0xc9, 0xf6, 0x62,
};
static const uint8_t tag_tc16[16] = {
    0x76, 0xfc, 0x6e, 0xce, 0x0f, 0x4e, 0x17, 0x68,
    0xcd, 0xdf, 0x88, 0x53, 0xbb, 0x2d, 0x55, 0x1b,
};

static const struct gcm_vector vectors[] = {
    { "TC2 AES-128 zero", k_zero16, 16, iv_zero, NULL, 0,
      k_zero16, ct_tc2, 16, tag_tc2 },
    { "TC4 AES-128 aad", k_tc4, 16, iv_tc4, aad_tc4, sizeof(aad_tc4),
      pt_tc4, ct_tc4, sizeof(pt_tc4), tag_tc4 },
    { "TC14 AES-256 zero", k_zero32, 32, iv_zero, NULL, 0,
      k_zero16, ct_tc14, 16, tag_tc14 },
    { "TC16 AES-256 aad", k_tc16, 32, iv_tc4, aad_tc4, sizeof(aad_tc4),
      pt_tc4, ct_tc16, sizeof(pt_tc4), tag_tc16 },
};

static Aes g_aes;   /* static: keeps the multi-KB Aes object off the stack */
static uint8_t g_out[64];
static uint8_t g_tag[16];

static int gcm_setkey(const struct gcm_vector *v)
{
    int rc = wc_AesInit(&g_aes, NULL, INVALID_DEVID);
    if (rc != 0) {
        return rc;
    }
    return wc_AesGcmSetKey(&g_aes, v->key, v->key_len);
}

static void test_aes_gcm_encrypt_known_answers(void)
{
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
        const struct gcm_vector *v = &vectors[i];
        TEST_ASSERT_MESSAGE(gcm_setkey(v) == 0, v->name);
        memset(g_out, 0, sizeof(g_out));
        memset(g_tag, 0, sizeof(g_tag));
        int rc = wc_AesGcmEncrypt(&g_aes, g_out, v->pt, v->len, v->iv, 12,
                                  g_tag, sizeof(g_tag), v->aad, v->aad_len);
        wc_AesFree(&g_aes);
        TEST_ASSERT_MESSAGE(rc == 0, v->name);
        TEST_ASSERT_MESSAGE(memcmp(v->ct, g_out, v->len) == 0, v->name);
        TEST_ASSERT_MESSAGE(memcmp(v->tag, g_tag, 16) == 0, v->name);
    }
}

static void test_aes_gcm_decrypt_known_answers(void)
{
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
        const struct gcm_vector *v = &vectors[i];
        TEST_ASSERT_MESSAGE(gcm_setkey(v) == 0, v->name);
        memset(g_out, 0, sizeof(g_out));
        int rc = wc_AesGcmDecrypt(&g_aes, g_out, v->ct, v->len, v->iv, 12,
                                  v->tag, 16, v->aad, v->aad_len);
        wc_AesFree(&g_aes);
        TEST_ASSERT_MESSAGE(rc == 0, v->name);
        TEST_ASSERT_MESSAGE(memcmp(v->pt, g_out, v->len) == 0, v->name);
    }
}

static void test_aes_gcm_decrypt_rejects_bad_tag(void)
{
    const struct gcm_vector *v = &vectors[3];
    uint8_t tag[16];
    memcpy(tag, v->tag, sizeof(tag));
    tag[15] ^= 0x01u;
    TEST_ASSERT_EQUAL_INT(0, gcm_setkey(v));
    int rc = wc_AesGcmDecrypt(&g_aes, g_out, v->ct, v->len, v->iv, 12,
                              tag, 16, v->aad, v->aad_len);
    wc_AesFree(&g_aes);
    TEST_ASSERT_EQUAL_INT(AES_GCM_AUTH_E, rc);
}

#define BENCH_BYTES (256u * 1024u)

static void test_aes_gcm_throughput(void)
{
    const struct gcm_vector *v = &vectors[3];   /* AES-256, as SSH */
    /* From the wolfssl heap, not .bss: test files are linked into
     * production images too. */
    uint8_t *buf = wolf_heap_alloc(BENCH_BYTES);
    TEST_ASSERT_NOT_NULL(buf);
    memset(buf, 0x5a, BENCH_BYTES);
    if (gcm_setkey(v) != 0) {
        wolf_heap_free(buf);
        TEST_ASSERT_MESSAGE(0, "wc_AesGcmSetKey failed");
    }
    uint64_t freq = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    int rc = wc_AesGcmEncrypt(&g_aes, buf, buf, BENCH_BYTES,
                              v->iv, 12, g_tag, sizeof(g_tag), NULL, 0);
    uint64_t t1 = timer_get_count();
    wc_AesFree(&g_aes);
    wolf_heap_free(buf);
    TEST_ASSERT_EQUAL_INT(0, rc);
    uint64_t us = ((t1 - t0) * 1000000ull) / (freq ? freq : 1);
    uint64_t kbps = us ? ((uint64_t)BENCH_BYTES * 1000000ull / 1024ull) / us : 0;
    uart_printf("[AES-GCM bench] AES-256-GCM encrypt %u KiB in %u us: %u KiB/s\r\n",
                (unsigned)(BENCH_BYTES / 1024u), (unsigned)us, (unsigned)kbps);
}

int test_suite_wolf_aes_gcm(void)
{
    UnityBegin("wolf_aes_gcm (AES-GCM known answers, #1559)");

    RUN_TEST(test_aes_gcm_encrypt_known_answers);
    RUN_TEST(test_aes_gcm_decrypt_known_answers);
    RUN_TEST(test_aes_gcm_decrypt_rejects_bad_tag);
    RUN_TEST(test_aes_gcm_throughput);

    return UnityEnd();
}

#else  /* !NET_SSHD */

typedef int test_wolf_aes_gcm_placeholder_t;

#endif /* NET_SSHD */
