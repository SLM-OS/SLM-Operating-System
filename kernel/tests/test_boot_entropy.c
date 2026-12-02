/*
 * test_boot_entropy.c - UEFI stub boot entropy hand-off (#1308).
 *
 * The EFI stub asks EFI_RNG_PROTOCOL for a seed before ExitBootServices
 * and leaves it in slmos_boot_entropy (.data); rng_init() absorbs it and
 * wipes it. These tests pin both halves:
 *   - efi_rng_fetch() against a fake boot-services table: protocol
 *     present, absent, present with a NULL interface, GetRNG failing, and
 *     a GetRNG that writes past the requested length (ARM64 platforms that
 *     build efi_stub.c only);
 *   - boot_entropy_copy() / boot_entropy_wipe(), and the live record
 *     after rng_init() (every platform).
 * End-to-end coverage, real firmware with and without the protocol:
 * `make test-qemu-uefi` (QEMU_RNG=on adds virtio-rng-pci). The same cases
 * run natively in `make test-boot-entropy-host`.
 */

#include "unity.h"
#include "../include/boot_entropy.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#if !defined(BOOT_ENTROPY_HOST_TEST)
#include "../include/rng.h"
#endif

#define ASSERT_SZ(e, a) TEST_ASSERT_EQUAL_UINT64((uint64_t)(e), (uint64_t)(a))

#if !defined(PLATFORM_X86_64) && !defined(PLATFORM_RASPI5)
#include "../arch/arm64/efi.h"

static efi_status_t g_locate_rc;
static efi_rng_protocol_t *g_locate_iface;
static efi_status_t g_rng_rc;
static uint64_t g_rng_len_seen;
static const efi_guid_t *g_rng_alg_seen;
static bool g_rng_overrun;
static int g_locate_calls;
static efi_guid_t g_guid_seen;

static efi_status_t fake_locate(const efi_guid_t *protocol, void *reg,
                                void **iface)
{
    (void)reg;
    g_locate_calls++;
    g_guid_seen = *protocol;
    *iface = g_locate_iface;
    return g_locate_rc;
}

static efi_status_t fake_get_rng(efi_rng_protocol_t *self,
                                 const efi_guid_t *alg, uint64_t len,
                                 uint8_t *value)
{
    (void)self;
    g_rng_alg_seen = alg;
    g_rng_len_seen = len;
    if (g_rng_rc == EFI_SUCCESS) {
        for (uint64_t i = 0; i < len; i++) {
            value[i] = (uint8_t)(0x40u + i);
        }
        if (g_rng_overrun) {
            value[len] = 0xEE;
        }
    }
    return g_rng_rc;
}

static efi_rng_protocol_t g_rng = { .get_info = NULL, .get_rng = fake_get_rng };

static efi_boot_services_t fake_bs(void)
{
    efi_boot_services_t bs = {0};
    bs.locate_protocol = fake_locate;
    g_locate_rc = EFI_SUCCESS;
    g_locate_iface = &g_rng;
    g_rng_rc = EFI_SUCCESS;
    g_rng_len_seen = 0;
    g_rng_alg_seen = (const efi_guid_t *)1;
    g_rng_overrun = false;
    g_locate_calls = 0;
    return bs;
}

static void fill_record(struct boot_entropy_record *r)
{
    r->status = 0x77;
    r->len = 0x77;
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        r->seed[i] = 0xCC;
    }
}

static void test_fetch_protocol_present(void)
{
    efi_boot_services_t bs = fake_bs();
    struct boot_entropy_record r;
    fill_record(&r);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_OK, efi_rng_fetch(&bs, &r));
    efi_guid_t want = EFI_RNG_PROTOCOL_GUID;
    TEST_ASSERT_TRUE(efi_guid_eq(&g_guid_seen, &want));
    TEST_ASSERT_EQUAL_INT(1, g_locate_calls);
    TEST_ASSERT_NULL(g_rng_alg_seen);           /* default algorithm */
    TEST_ASSERT_EQUAL_UINT64(BOOT_ENTROPY_REQUEST, g_rng_len_seen);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_OK, r.status);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_REQUEST, r.len);
    TEST_ASSERT_EQUAL_UINT64(EFI_SUCCESS, r.efi_status);
    for (size_t i = 0; i < BOOT_ENTROPY_REQUEST; i++) {
        TEST_ASSERT_EQUAL_UINT8((uint8_t)(0x40u + i), r.seed[i]);
    }
    for (size_t i = BOOT_ENTROPY_REQUEST; i < BOOT_ENTROPY_MAX; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, r.seed[i]);   /* old bytes cleared */
    }
}

static void test_fetch_protocol_absent(void)
{
    efi_boot_services_t bs = fake_bs();
    g_locate_rc = EFI_NOT_FOUND;
    g_locate_iface = NULL;
    struct boot_entropy_record r;
    fill_record(&r);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_ABSENT, efi_rng_fetch(&bs, &r));
    TEST_ASSERT_EQUAL_UINT32(0, r.len);
    TEST_ASSERT_EQUAL_UINT64(EFI_NOT_FOUND, r.efi_status);
    TEST_ASSERT_EQUAL_UINT64(0, g_rng_len_seen);  /* GetRNG never called */
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, r.seed[i]);
    }
    uint8_t out[BOOT_ENTROPY_MAX];
    ASSERT_SZ(0, boot_entropy_copy(&r, out, sizeof(out)));
}

static void test_fetch_success_with_null_interface(void)
{
    efi_boot_services_t bs = fake_bs();
    g_locate_iface = NULL;
    struct boot_entropy_record r;
    fill_record(&r);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_ABSENT, efi_rng_fetch(&bs, &r));
    TEST_ASSERT_EQUAL_UINT32(0, r.len);
}

static void test_fetch_no_locate_protocol(void)
{
    efi_boot_services_t bs = fake_bs();
    bs.locate_protocol = NULL;
    struct boot_entropy_record r;
    fill_record(&r);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_ABSENT, efi_rng_fetch(&bs, &r));
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_ABSENT, efi_rng_fetch(NULL, &r));
}

static void test_fetch_get_rng_fails(void)
{
    efi_boot_services_t bs = fake_bs();
    g_rng_rc = EFI_DEVICE_ERROR;
    struct boot_entropy_record r;
    fill_record(&r);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_FAILED, efi_rng_fetch(&bs, &r));
    TEST_ASSERT_EQUAL_UINT32(0, r.len);
    TEST_ASSERT_EQUAL_UINT64(EFI_DEVICE_ERROR, r.efi_status);
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, r.seed[i]);
    }
}

static void test_fetch_get_rng_overrun_rejected(void)
{
    efi_boot_services_t bs = fake_bs();
    g_rng_overrun = true;
    struct boot_entropy_record r;
    fill_record(&r);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_FAILED, efi_rng_fetch(&bs, &r));
    TEST_ASSERT_EQUAL_UINT32(0, r.len);
    TEST_ASSERT_EQUAL_UINT64(EFI_DEVICE_ERROR, r.efi_status);
}
#endif /* efi_stub.c platforms */

static void test_copy_rejects_bad_records(void)
{
    struct boot_entropy_record r = { .status = BOOT_ENTROPY_OK, .len = 16 };
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        r.seed[i] = (uint8_t)(i + 1);
    }
    uint8_t out[BOOT_ENTROPY_MAX] = {0};

    ASSERT_SZ(16, boot_entropy_copy(&r, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT8(1, out[0]);
    TEST_ASSERT_EQUAL_UINT8(16, out[15]);
    ASSERT_SZ(8, boot_entropy_copy(&r, out, 8));  /* capped */

    r.len = BOOT_ENTROPY_MAX + 1;
    ASSERT_SZ(0, boot_entropy_copy(&r, out, sizeof(out)));
    r.len = 0;
    ASSERT_SZ(0, boot_entropy_copy(&r, out, sizeof(out)));
    r.len = 16;
    uint32_t not_ok[] = { BOOT_ENTROPY_NOT_UEFI, BOOT_ENTROPY_ABSENT,
                          BOOT_ENTROPY_FAILED, BOOT_ENTROPY_CONSUMED, 0 };
    for (size_t i = 0; i < sizeof(not_ok) / sizeof(not_ok[0]); i++) {
        r.status = not_ok[i];
        ASSERT_SZ(0, boot_entropy_copy(&r, out, sizeof(out)));
    }
    r.status = BOOT_ENTROPY_OK;
    ASSERT_SZ(0, boot_entropy_copy(NULL, out, sizeof(out)));
    ASSERT_SZ(0, boot_entropy_copy(&r, NULL, sizeof(out)));
    ASSERT_SZ(0, boot_entropy_copy(&r, out, 0));
}

static void test_wipe_consumes(void)
{
    struct boot_entropy_record r = { .status = BOOT_ENTROPY_OK, .len = 32 };
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        r.seed[i] = 0x5A;
    }
    boot_entropy_wipe(&r);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_CONSUMED, r.status);
    TEST_ASSERT_EQUAL_UINT32(32, r.len);         /* kept for the report */
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, r.seed[i]);
    }
    uint8_t out[BOOT_ENTROPY_MAX];
    ASSERT_SZ(0, boot_entropy_copy(&r, out, sizeof(out)));

    /* A record that held no seed keeps its status. */
    struct boot_entropy_record a = { .status = BOOT_ENTROPY_ABSENT };
    boot_entropy_wipe(&a);
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_ABSENT, a.status);
    boot_entropy_wipe(NULL);
}

static void test_status_names(void)
{
    TEST_ASSERT_EQUAL_STRING("n/a", boot_entropy_status_name(BOOT_ENTROPY_NOT_UEFI));
    TEST_ASSERT_EQUAL_STRING("absent", boot_entropy_status_name(BOOT_ENTROPY_ABSENT));
    TEST_ASSERT_EQUAL_STRING("failed", boot_entropy_status_name(BOOT_ENTROPY_FAILED));
    TEST_ASSERT_EQUAL_STRING("ok", boot_entropy_status_name(BOOT_ENTROPY_OK));
    TEST_ASSERT_EQUAL_STRING("consumed", boot_entropy_status_name(BOOT_ENTROPY_CONSUMED));
    TEST_ASSERT_EQUAL_STRING("bad", boot_entropy_status_name(0));
}

/*
 * The live record after rng_init(): never a seed left in .data. The test
 * kernel is not a UEFI-direct boot under `make test` (n/a), but on a
 * UEFI-direct hardware suite run the record reads consumed, absent or
 * failed; all are accepted, OK is not.
 */
static void test_live_record_wiped_after_rng_init(void)
{
    uint32_t st = slmos_boot_entropy.status;
    TEST_ASSERT_TRUE(st == BOOT_ENTROPY_NOT_UEFI || st == BOOT_ENTROPY_ABSENT ||
                     st == BOOT_ENTROPY_FAILED || st == BOOT_ENTROPY_CONSUMED);
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, slmos_boot_entropy.seed[i]);
    }
}

#if !defined(BOOT_ENTROPY_HOST_TEST)
/*
 * rng_init's boot-record step (the same helper it runs on
 * slmos_boot_entropy): a valid seed is absorbed, counted and wiped; a
 * record without one adds nothing. The QEMU test kernel is never a
 * UEFI-direct boot, so the live record can't show a lost wipe; this can.
 * Kernel only: the host build has no rng.c.
 */
static void test_rng_init_step_absorbs_and_wipes(void)
{
    (void)rng_init();       /* no-op once kernel_main has run it */
    struct boot_entropy_record r = { .status = BOOT_ENTROPY_OK,
                                     .len = BOOT_ENTROPY_REQUEST };
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        r.seed[i] = (uint8_t)(0x90u + i);
    }
    ASSERT_SZ(BOOT_ENTROPY_REQUEST, rng_test_absorb_boot_record(&r));
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_CONSUMED, r.status);
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, r.seed[i]);
    }
    /* Absorbed once only. */
    ASSERT_SZ(0, rng_test_absorb_boot_record(&r));

    struct boot_entropy_record a = { .status = BOOT_ENTROPY_ABSENT };
    ASSERT_SZ(0, rng_test_absorb_boot_record(&a));
    TEST_ASSERT_EQUAL_UINT32(BOOT_ENTROPY_ABSENT, a.status);

    /* The pool still serves bytes afterwards. */
    uint8_t out[16];
    TEST_ASSERT_EQUAL_INT(0, rng_get_bytes(out, sizeof(out)));
}
#endif

int test_suite_boot_entropy(void)
{
    UnityBegin("Boot entropy hand-off (#1308)");
#if !defined(PLATFORM_X86_64) && !defined(PLATFORM_RASPI5)
    RUN_TEST(test_fetch_protocol_present);
    RUN_TEST(test_fetch_protocol_absent);
    RUN_TEST(test_fetch_success_with_null_interface);
    RUN_TEST(test_fetch_no_locate_protocol);
    RUN_TEST(test_fetch_get_rng_fails);
    RUN_TEST(test_fetch_get_rng_overrun_rejected);
#endif
    RUN_TEST(test_copy_rejects_bad_records);
    RUN_TEST(test_wipe_consumes);
    RUN_TEST(test_status_names);
    RUN_TEST(test_live_record_wiped_after_rng_init);
#if !defined(BOOT_ENTROPY_HOST_TEST)
    RUN_TEST(test_rng_init_step_absorbs_and_wipes);
#endif
    return UnityEnd();
}
