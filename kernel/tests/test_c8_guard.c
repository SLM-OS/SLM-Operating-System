/*
 * test_c8_guard.c - PCIe C8 / RJ45 power guard and boot decision (#25).
 *
 * Runs on every platform. QEMU boots are not UEFI-direct unless the test
 * kernel was started through the EFI stub, so the tests set the boot
 * source explicitly for each row and restore it afterwards. The DIRECT
 * rows test the guard's "not a UEFI boot" arm, which QEMU -kernel, Pi 5
 * and x86-64 take; the code is PCIE_C8_REFUSED_NOT_UEFI (-21).
 *
 * What a test can tell apart: a refusal (PCIE_C8_REFUSED_*: nothing
 * attempted, no C8 access) from a failure (PCIE_C8_FAILED_*), and, from
 * pcie_c8_guard_test_power_queries, whether the powered predicate was
 * asked at all (it must not be on a boot that is not UEFI-direct).
 */
#include "unity.h"
#include "test_harness.h"
#include "pcie_c8_guard.h"
#include "boot_source.h"
#if !defined(PLATFORM_X86_64)
#include "pcie_tegra194.h"   /* C1 strong tegra_pcie_c8_is_powered() */
#endif

#include <stdint.h>
#include <string.h>

#if defined(ENABLE_BOOT_TESTS)
static uint32_t saved_boot_source;

static void set_boot(uint32_t src)
{
    slmos_boot_source = src;
}

static void begin(uint32_t src)
{
    saved_boot_source = slmos_boot_source;
    set_boot(src);
    pcie_c8_guard_test_force_powered(-1);
}

static void end(void)
{
    pcie_c8_guard_test_force_powered(-1);
    set_boot(saved_boot_source);
}
#endif /* ENABLE_BOOT_TESTS */

/* ---- Codes ---- */

static void test_codes_are_distinct_and_classified(void)
{
    const int codes[] = {
        PCIE_C8_OK, PCIE_C8_REFUSED_NOT_POWERED, PCIE_C8_REFUSED_NOT_UEFI,
        PCIE_C8_REFUSED_NO_BPMP, PCIE_C8_FAILED_BRINGUP, PCIE_C8_FAILED_LINK,
    };
    const unsigned n = sizeof(codes) / sizeof(codes[0]);
    for (unsigned i = 0; i < n; i++) {
        for (unsigned j = i + 1; j < n; j++) {
            TEST_ASSERT_NOT_EQUAL(codes[i], codes[j]);
        }
        /* Never the generic -1 / -2 of pcie_tegra194.c. */
        TEST_ASSERT_NOT_EQUAL(-1, codes[i]);
        TEST_ASSERT_NOT_EQUAL(-2, codes[i]);
        TEST_ASSERT_TRUE(strcmp("unknown", pcie_c8_strerror(codes[i])) != 0);
    }
    TEST_ASSERT_TRUE(pcie_c8_rc_is_refusal(PCIE_C8_REFUSED_NOT_POWERED));
    TEST_ASSERT_TRUE(pcie_c8_rc_is_refusal(PCIE_C8_REFUSED_NOT_UEFI));
    TEST_ASSERT_TRUE(pcie_c8_rc_is_refusal(PCIE_C8_REFUSED_NO_BPMP));
    TEST_ASSERT_FALSE(pcie_c8_rc_is_refusal(PCIE_C8_FAILED_BRINGUP));
    TEST_ASSERT_FALSE(pcie_c8_rc_is_refusal(PCIE_C8_FAILED_LINK));
    TEST_ASSERT_FALSE(pcie_c8_rc_is_refusal(PCIE_C8_OK));
    TEST_ASSERT_TRUE(pcie_c8_rc_is_failure(PCIE_C8_FAILED_BRINGUP));
    TEST_ASSERT_TRUE(pcie_c8_rc_is_failure(PCIE_C8_FAILED_LINK));
    TEST_ASSERT_FALSE(pcie_c8_rc_is_failure(PCIE_C8_REFUSED_NOT_UEFI));
    TEST_ASSERT_FALSE(pcie_c8_rc_is_failure(PCIE_C8_OK));
    TEST_ASSERT_EQUAL_STRING("unknown", pcie_c8_strerror(-1));
}

/* ---- Decision table ---- */

static unsigned fake_calls;
static bool fake_answer;
static bool fake_powered(void)
{
    fake_calls++;
    return fake_answer;
}

static void test_decide_table(void)
{
    static const struct {
        bool uefi, bpmp, powered;
        int want;
        bool asks;
    } rows[] = {
        /* Not a UEFI boot: refused before BPMP or power is looked at. */
        { false, false, false, PCIE_C8_REFUSED_NOT_UEFI,       false },
        { false, true,  true,  PCIE_C8_REFUSED_NOT_UEFI,       false },
        { true,  false, true,  PCIE_C8_REFUSED_NO_BPMP,     false },
        { true,  true,  false, PCIE_C8_REFUSED_NOT_POWERED, true  },
        { true,  true,  true,  PCIE_C8_OK,                  true  },
    };
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        fake_calls = 0;
        fake_answer = rows[i].powered;
        int rc = pcie_c8_nic_boot_decide(rows[i].uefi, rows[i].bpmp, fake_powered);
        TEST_ASSERT_EQUAL_INT(rows[i].want, rc);
        TEST_ASSERT_EQUAL_UINT(rows[i].asks ? 1u : 0u, fake_calls);
    }
    /* A missing predicate reads as "not powered", never as OK. */
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_POWERED,
                          pcie_c8_nic_boot_decide(true, true, NULL));
}

#if defined(ENABLE_BOOT_TESTS)
/* ---- Not a UEFI boot (DIRECT): refuse without asking ---- */

static void test_non_uefi_boot_refuses_without_power_query_body(void)
{
    pcie_c8_guard_test_force_powered(1);   /* even if something says powered */
    uint32_t q0 = pcie_c8_guard_test_power_queries;
    uint32_t p0 = pcie_c8_guard_test_refusals_printed;

    TEST_ASSERT_FALSE(pcie_c8_is_powered());
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_UEFI, pcie_c8_mmio_check());
    TEST_ASSERT_EQUAL_UINT(p0, pcie_c8_guard_test_refusals_printed);  /* quiet */
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_UEFI, pcie_c8_mmio_guard("test"));
    TEST_ASSERT_EQUAL_UINT(p0 + 1u, pcie_c8_guard_test_refusals_printed);
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_UEFI, pcie_c8_bringup_guard("test"));
    TEST_ASSERT_EQUAL_UINT(p0 + 2u, pcie_c8_guard_test_refusals_printed);
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_UEFI, pcie_c8_nic_boot_hook(true));
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_UEFI, pcie_c8_nic_boot_result());

    TEST_ASSERT_EQUAL_UINT(q0, pcie_c8_guard_test_power_queries);
}

/* ---- UEFI-direct boot ---- */

static void test_uefi_unpowered_is_refused_powered_is_allowed_body(void)
{
    uint32_t p0 = pcie_c8_guard_test_refusals_printed;

    pcie_c8_guard_test_force_powered(0);
    TEST_ASSERT_FALSE(pcie_c8_is_powered());
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_POWERED, pcie_c8_mmio_check());
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_POWERED, pcie_c8_mmio_guard("test"));
    TEST_ASSERT_EQUAL_UINT(p0 + 1u, pcie_c8_guard_test_refusals_printed);
    /* The bring-up guard does not ask for power: pcietrain powers C8. */
    TEST_ASSERT_EQUAL_INT(PCIE_C8_OK, pcie_c8_bringup_guard("test"));

    pcie_c8_guard_test_force_powered(1);
    TEST_ASSERT_TRUE(pcie_c8_is_powered());
    TEST_ASSERT_EQUAL_INT(PCIE_C8_OK, pcie_c8_mmio_check());
    TEST_ASSERT_EQUAL_INT(PCIE_C8_OK, pcie_c8_mmio_guard("test"));
    TEST_ASSERT_EQUAL_UINT(p0 + 1u, pcie_c8_guard_test_refusals_printed);
}

static void test_uefi_boot_hook_rows_body(void)
{
    uint32_t q0 = pcie_c8_guard_test_power_queries;
    pcie_c8_guard_test_force_powered(1);
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NO_BPMP, pcie_c8_nic_boot_hook(false));
    TEST_ASSERT_EQUAL_UINT(q0, pcie_c8_guard_test_power_queries);

    pcie_c8_guard_test_force_powered(0);
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_POWERED, pcie_c8_nic_boot_hook(true));
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_POWERED, pcie_c8_nic_boot_result());

    pcie_c8_guard_test_force_powered(1);
    TEST_ASSERT_EQUAL_INT(PCIE_C8_OK, pcie_c8_nic_boot_hook(true));
    TEST_ASSERT_EQUAL_INT(PCIE_C8_OK, pcie_c8_nic_boot_result());
}

/*
 * Unforced, the guard follows tegra_pcie_c8_is_powered(): C1's flag on
 * ARM64 (pcie_tegra234_c8_cold.c), the weak always-false default on
 * x86-64, which builds no C8. A boot that is not UEFI-direct is refused
 * either way.
 */
bool tegra_pcie_c8_is_powered(void);

static void test_guard_follows_c8_predicate_body(void)
{
    bool powered = tegra_pcie_c8_is_powered();
#if defined(PLATFORM_X86_64)
    TEST_ASSERT_FALSE(powered);
#endif
    TEST_ASSERT_EQUAL_INT(powered ? PCIE_C8_OK : PCIE_C8_REFUSED_NOT_POWERED,
                          pcie_c8_mmio_check());
    TEST_ASSERT_EQUAL(powered, pcie_c8_is_powered());
    set_boot(BOOT_SOURCE_DIRECT);
    TEST_ASSERT_EQUAL_INT(PCIE_C8_REFUSED_NOT_UEFI, pcie_c8_mmio_check());
    TEST_ASSERT_FALSE(pcie_c8_is_powered());
}

/*
 * Wrappers: Unity's asserts return from the function that failed, so the
 * boot source and the forced power state are restored here even when a
 * body stops early. A test kernel must never carry on with a faked
 * boot source: left at UEFI on a QEMU or Pi 5 boot, every UEFI-only
 * driver arm would run against hardware the boot never brought up.
 */
#define WITH_BOOT(name, src) \
    static void name(void) { begin(src); name##_body(); end(); }
WITH_BOOT(test_non_uefi_boot_refuses_without_power_query, BOOT_SOURCE_DIRECT)
WITH_BOOT(test_uefi_unpowered_is_refused_powered_is_allowed, BOOT_SOURCE_UEFI)
WITH_BOOT(test_uefi_boot_hook_rows, BOOT_SOURCE_UEFI)
WITH_BOOT(test_guard_follows_c8_predicate, BOOT_SOURCE_UEFI)
#endif /* ENABLE_BOOT_TESTS */

int test_suite_c8_guard(void)
{
    UnityBegin("test_c8_guard.c");
    RUN_TEST(test_codes_are_distinct_and_classified);
    RUN_TEST(test_decide_table);
#if defined(ENABLE_BOOT_TESTS)  /* the force and counter hooks exist only there */
    RUN_TEST(test_non_uefi_boot_refuses_without_power_query);
    RUN_TEST(test_uefi_unpowered_is_refused_powered_is_allowed);
    RUN_TEST(test_uefi_boot_hook_rows);
    RUN_TEST(test_guard_follows_c8_predicate);
#endif
    return UnityEnd();
}
