/*
 * test_boot_entry.c - the "unsupported entry" decision (#1252, ADR 0018).
 *
 * Jetson boots UEFI-direct only. kernel_main refuses any other entry on a
 * Jetson build right after uart_init(), before dtb_parse, through
 * jetson_refuse_unsupported_entry(), which tests boot_entry_supported()
 * (boot_source.h) and, on refusal, prints the banner and the refusal line
 * itself and halts. The refusal itself can only be seen on a Jetson that
 * was entered some other way, so the decision is pinned here instead:
 *
 *   - boot_entry_supported_on(jetson, src) for both platform answers and
 *     for the two real records (DIRECT, UEFI) plus values neither path
 *     writes (0, 3, 0xFFFFFFFF). Jetson accepts UEFI alone; every other
 *     platform accepts every record.
 *   - boot_entry_supported(slmos_boot_source) on the running boot: the
 *     boot that runs this suite was accepted, so the check must hold
 *     The suite runs on QEMU -kernel and x86-64 Multiboot2 (`make test`)
 *     and on Pi 5 hardware suite boots, all DIRECT, and on Jetson
 *     hardware suite boots, UEFI. No make target runs the suite on a QEMU
 *     UEFI boot (`make test-qemu-uefi` boots the shell kernel), so the
 *     UEFI running-boot case is seen on Jetson hardware only, as
 *     "boot-entry: boot source 2".
 *
 * Pure logic, no MMIO. Runs on every platform.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/boot_source.h"
#include "../include/uart.h"

#include <stdbool.h>
#include <stdint.h>

static const uint32_t entry_sources[] = {
    BOOT_SOURCE_DIRECT,
    BOOT_SOURCE_UEFI,
    0u,
    3u,
    0xFFFFFFFFu,
};

#define N_ENTRY_SOURCES (sizeof(entry_sources) / sizeof(entry_sources[0]))

/* The two records must stay distinct from the "neither" values above,
 * or the table would test a real record twice. */
static void test_boot_entry_records_are_distinct(void)
{
    TEST_ASSERT_NOT_EQUAL(BOOT_SOURCE_DIRECT, BOOT_SOURCE_UEFI);
    for (unsigned i = 2; i < N_ENTRY_SOURCES; i++) {
        TEST_ASSERT_NOT_EQUAL(BOOT_SOURCE_DIRECT, entry_sources[i]);
        TEST_ASSERT_NOT_EQUAL(BOOT_SOURCE_UEFI, entry_sources[i]);
    }
}

/* Jetson: only a UEFI-direct entry is supported. DIRECT (on Jetson only a
 * kexec from Linux can produce it) and any unknown value are refused. */
static void test_boot_entry_jetson_accepts_uefi_only(void)
{
    for (unsigned i = 0; i < N_ENTRY_SOURCES; i++) {
        bool want = entry_sources[i] == BOOT_SOURCE_UEFI;
        TEST_ASSERT_EQUAL_INT(want ? 1 : 0,
                              boot_entry_supported_on(true, entry_sources[i]) ? 1 : 0);
    }
    TEST_ASSERT_TRUE(boot_entry_supported_on(true, BOOT_SOURCE_UEFI));
    TEST_ASSERT_FALSE(boot_entry_supported_on(true, BOOT_SOURCE_DIRECT));
}

/* Every other platform: no entry is refused. QEMU -kernel, Pi 5 and x86-64
 * write DIRECT; QEMU's UEFI path writes UEFI. */
static void test_boot_entry_other_platforms_accept_all(void)
{
    for (unsigned i = 0; i < N_ENTRY_SOURCES; i++) {
        TEST_ASSERT_TRUE_MESSAGE(boot_entry_supported_on(false, entry_sources[i]),
                                 "non-Jetson entry decision");
    }
}

/* The wrapper kernel_main calls picks the rule of the platform it was
 * built for, and the boot running this suite passes it. */
static void test_boot_entry_running_boot_is_supported(void)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    const bool jetson = true;
#else
    const bool jetson = false;
#endif
    uart_printf("  boot-entry: boot source %u (%s), jetson build %d\n",
                (unsigned)slmos_boot_source,
                boot_source_is_uefi() ? "UEFI-direct" : "direct load",
                jetson ? 1 : 0);
    for (unsigned i = 0; i < N_ENTRY_SOURCES; i++) {
        TEST_ASSERT_EQUAL_INT(boot_entry_supported_on(jetson, entry_sources[i]) ? 1 : 0,
                              boot_entry_supported(entry_sources[i]) ? 1 : 0);
    }
    TEST_ASSERT_TRUE(boot_entry_supported(slmos_boot_source));
}

int test_suite_boot_entry(void)
{
    UnityBegin("test_boot_entry.c");
    RUN_TEST(test_boot_entry_records_are_distinct);
    RUN_TEST(test_boot_entry_jetson_accepts_uefi_only);
    RUN_TEST(test_boot_entry_other_platforms_accept_all);
    RUN_TEST(test_boot_entry_running_boot_is_supported);
    return UnityEnd();
}
