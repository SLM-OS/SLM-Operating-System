/*
 * test_efi_reloc.c - efi_check_relocation() decision tests (#26)
 *
 * UEFI-direct boot loads the PE image wherever the firmware likes; the
 * EFI stub then decides, from the UEFI memory map, whether boot.S may
 * copy the kernel to its link address after ExitBootServices. A wrong
 * "OK" overwrites firmware runtime memory, the DTB or the copy loop
 * itself, and the board dies with no console output, so the decision
 * is pinned here with synthetic maps.
 *
 * The maps below use the layout seen on jetson-nano-2 (UEFI 36.4.7):
 * link base 0x80000000 inside a ConventionalMemory block, image loaded
 * as LoaderCode near 0x25C870000, DTB in BootServicesData.
 *
 * Built for every ARM64 platform that compiles efi_stub.c (not Pi 5,
 * which has no PE header).
 */

#include "unity.h"
#include "../arch/arm64/efi.h"
#include "../include/boot_source.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define LINK   0x80000000ULL
#define SIZE   0x01950000ULL           /* SizeOfImage of a Jetson build */
#define LOAD   0x25C870000ULL
#define FDT    0x2679DF000ULL
#define FDTSZ  0x000F39DCULL
#define PAGES(bytes) ((bytes) / EFI_PAGE_SIZE)

static efi_memory_desc_t desc(uint32_t type, uint64_t start, uint64_t bytes)
{
    efi_memory_desc_t d = {
        .type = type, .pad = 0, .phys_start = start,
        .virt_start = 0, .num_pages = PAGES(bytes), .attribute = 0,
    };
    return d;
}

static efi_reloc_verdict_t check(const efi_memory_desc_t *map, size_t n,
                                 uint64_t src, uint64_t dst,
                                 uint64_t fdt)
{
    return efi_check_relocation(map, n * sizeof(*map), sizeof(*map),
                                src, dst, SIZE, fdt, FDTSZ);
}

/* The jetson-nano-2 case: free destination, image and DTB far away. */
static void test_reloc_ok_conventional_dest(void)
{
    efi_memory_desc_t map[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x3E000000ULL),
        desc(EFI_RUNTIME_SERVICES_DATA, 0xFFFE0000ULL, 0x20000ULL),
        desc(EFI_LOADER_CODE, LOAD - 0xD000, SIZE + 0x10000),
        desc(EFI_BOOT_SERVICES_DATA, 0x266CAC000ULL, 0x3CA4000ULL),
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_OK, check(map, 4, LOAD, LINK, FDT));
}

/* Firmware honoured ImageBase: nothing to copy, map is irrelevant. */
static void test_reloc_not_needed_at_link(void)
{
    efi_memory_desc_t map[] = {
        desc(EFI_LOADER_CODE, LINK, SIZE),
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_NOT_NEEDED,
                          check(map, 1, LINK, LINK, FDT));
}

/* Boot-services and loader memory become the OS's after EBS. */
static void test_reloc_ok_bootservices_and_loader_mix(void)
{
    efi_memory_desc_t map[] = {
        desc(EFI_BOOT_SERVICES_CODE, LINK, 0x400000ULL),
        desc(EFI_BOOT_SERVICES_DATA, LINK + 0x400000ULL, 0x400000ULL),
        desc(EFI_LOADER_DATA, LINK + 0x800000ULL, 0x100000ULL),
        desc(EFI_CONVENTIONAL_MEMORY, LINK + 0x900000ULL, 0x2000000ULL),
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_OK, check(map, 4, LOAD, LINK, FDT));
}

/* Runtime-services memory in the destination must survive EBS. */
static void test_reloc_rejects_runtime_in_dest(void)
{
    efi_memory_desc_t map[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x800000ULL),
        desc(EFI_RUNTIME_SERVICES_CODE, LINK + 0x800000ULL, 0x10000ULL),
        desc(EFI_CONVENTIONAL_MEMORY, LINK + 0x810000ULL, 0x2000000ULL),
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_DEST_BUSY,
                          check(map, 3, LOAD, LINK, FDT));
}

/* Reserved / ACPI / MMIO are equally off-limits. */
static void test_reloc_rejects_reserved_acpi_mmio(void)
{
    static const uint32_t bad[] = {
        EFI_RESERVED_MEMORY_TYPE, EFI_RUNTIME_SERVICES_DATA,
        EFI_UNUSABLE_MEMORY, EFI_ACPI_RECLAIM_MEMORY, EFI_ACPI_MEMORY_NVS,
        EFI_MEMORY_MAPPED_IO, EFI_PERSISTENT_MEMORY,
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        efi_memory_desc_t map[] = {
            desc(bad[i], LINK + SIZE - 0x1000ULL, 0x1000ULL),
            desc(EFI_CONVENTIONAL_MEMORY, LINK, SIZE - 0x1000ULL),
        };
        TEST_ASSERT_EQUAL_INT(EFI_RELOC_DEST_BUSY,
                              check(map, 2, LOAD, LINK, FDT));
    }
}

/* A hole in the map (e.g. the OP-TEE carveout) is not RAM. */
static void test_reloc_rejects_hole_in_dest(void)
{
    efi_memory_desc_t map[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x1000000ULL),
        /* gap of 0x10000 */
        desc(EFI_CONVENTIONAL_MEMORY, LINK + 0x1010000ULL, 0x2000000ULL),
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_DEST_NOT_RAM,
                          check(map, 2, LOAD, LINK, FDT));
}

/* Destination running off the end of the last descriptor. */
static void test_reloc_rejects_dest_past_end_of_ram(void)
{
    efi_memory_desc_t map[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, SIZE - 0x10000ULL),
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_DEST_NOT_RAM,
                          check(map, 1, LOAD, LINK, FDT));
}

/* Overlapping load/link ranges in either direction are refused: the
 * copy loop executes from the source and could overwrite itself. */
static void test_reloc_rejects_overlap(void)
{
    efi_memory_desc_t map[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x4000000ULL),
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_OVERLAP,
                          check(map, 1, LINK + 0x100000ULL, LINK, FDT));
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_OVERLAP,
                          check(map, 1, LINK - 0x100000ULL, LINK, FDT));
    /* Exactly adjacent is fine. */
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_OK,
                          check(map, 1, LINK + SIZE, LINK, FDT));
}

/* The copy must not overwrite the DTB before kernel_main parses it. */
static void test_reloc_rejects_fdt_in_dest(void)
{
    efi_memory_desc_t map[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x4000000ULL),
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_FDT_IN_DEST,
                          check(map, 1, LOAD, LINK, LINK + 0x200000ULL));
    /* DTB straddling the end of the destination still counts. */
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_FDT_IN_DEST,
                          check(map, 1, LOAD, LINK, LINK + SIZE - 0x1000ULL));
    /* No DTB (ACPI firmware) is not an error. */
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_OK, check(map, 1, LOAD, LINK, 0));
}

/* Firmware descriptors are often larger than the spec struct; the
 * walk must use desc_size as its stride, and refuse a smaller one. */
static void test_reloc_honours_desc_size_stride(void)
{
    struct wide_desc {
        efi_memory_desc_t d;
        uint64_t vendor_extra;
    } map[2] = {
        { desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x1000000ULL), 0xFFFFFFFFULL },
        { desc(EFI_RUNTIME_SERVICES_DATA, LINK + 0x1000000ULL, 0x10000ULL),
          0 },
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_DEST_BUSY,
        efi_check_relocation(&map[0].d, sizeof(map), sizeof(map[0]),
                             LOAD, LINK, SIZE, FDT, FDTSZ));
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_BAD_MAP,
        efi_check_relocation(&map[0].d, sizeof(map), 16,
                             LOAD, LINK, SIZE, FDT, FDTSZ));
}

/* A descriptor whose size or end wraps 64 bits is malformed; summing
 * its coverage could hide a hole, so the whole map is refused. */
static void test_reloc_rejects_overflowing_descriptor(void)
{
    efi_memory_desc_t map[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x4000000ULL),
        desc(EFI_CONVENTIONAL_MEMORY, 0xFFFFFFFFFFFF0000ULL, 0x20000ULL),
    };
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_BAD_MAP, check(map, 2, LOAD, LINK, FDT));
    map[1].phys_start = 0x300000000ULL;
    map[1].num_pages = UINT64_MAX / 2;
    TEST_ASSERT_EQUAL_INT(EFI_RELOC_BAD_MAP, check(map, 2, LOAD, LINK, FDT));
}

static void test_mem_type_free_after_ebs(void)
{
    TEST_ASSERT_TRUE(efi_mem_type_free_after_ebs(EFI_LOADER_CODE));
    TEST_ASSERT_TRUE(efi_mem_type_free_after_ebs(EFI_LOADER_DATA));
    TEST_ASSERT_TRUE(efi_mem_type_free_after_ebs(EFI_BOOT_SERVICES_CODE));
    TEST_ASSERT_TRUE(efi_mem_type_free_after_ebs(EFI_BOOT_SERVICES_DATA));
    TEST_ASSERT_TRUE(efi_mem_type_free_after_ebs(EFI_CONVENTIONAL_MEMORY));
    TEST_ASSERT_FALSE(efi_mem_type_free_after_ebs(EFI_RESERVED_MEMORY_TYPE));
    TEST_ASSERT_FALSE(efi_mem_type_free_after_ebs(EFI_RUNTIME_SERVICES_CODE));
    TEST_ASSERT_FALSE(efi_mem_type_free_after_ebs(EFI_RUNTIME_SERVICES_DATA));
    TEST_ASSERT_FALSE(efi_mem_type_free_after_ebs(EFI_ACPI_RECLAIM_MEMORY));
    TEST_ASSERT_FALSE(efi_mem_type_free_after_ebs(EFI_MEMORY_MAPPED_IO));
}

/* The boot source must read UEFI exactly when the EFI stub ran (#1231).
 * The stub writes two records at the same point (efi_stub.c): the boot
 * source drivers use (slmos_boot_source, main.c) and a marker that only
 * this test reads (slmos_efi_stub_marker, efi_stub.c, a different
 * object). A QEMU -kernel or kexec boot leaves both at their
 * initialisers, a UEFI-direct boot sets both, and anything else, such as
 * a stray store or the record moved to .bss, fails here. With the marker
 * alone a UEFI-direct boot that lost its boot source would fail too:
 * xhci_init would touch unpowered XUSB. The UEFI side across the
 * relocation is also checked by `make test-qemu-uefi`, which looks for
 * "Boot source: UEFI-direct" on the console. */
static void test_boot_source_matches_stub_marker(void)
{
    uint64_t marker = slmos_efi_stub_marker;
    if (marker == EFI_STUB_MARKER_RAN) {
        TEST_ASSERT_EQUAL_UINT32(BOOT_SOURCE_UEFI, slmos_boot_source);
        TEST_ASSERT_TRUE(boot_source_is_uefi());
    } else {
        TEST_ASSERT_EQUAL_HEX64(EFI_STUB_MARKER_UNSET, marker);
        TEST_ASSERT_EQUAL_UINT32(BOOT_SOURCE_DIRECT, slmos_boot_source);
        TEST_ASSERT_FALSE(boot_source_is_uefi());
    }
}

/* ---------------------------------------------------------------------
 * #25 fast path: efi_prereloc_allowed() and efi_prerelocate().
 *
 * The stub copies the image and zeroes the BSS after ExitBootServices
 * with UEFI's MMU, page tables and stack still live, so the destination
 * must hold nothing UEFI maps specially (W^X code pages, translation
 * tables in BootServicesData, the stub's own LoaderData pool, the
 * stack). Only EfiConventionalMemory qualifies; anything else leaves the
 * copy to boot.S's caches-off fallback.
 * ------------------------------------------------------------------- */

#define SP_FAR  0x25F000000ULL   /* UEFI stack on nano-2: high BootServicesData */

static bool prereloc(const efi_memory_desc_t *map, size_t n, uint64_t sp)
{
    return efi_prereloc_allowed(map, n * sizeof(*map), sizeof(*map),
                                LINK, SIZE, sp, EFI_PRERELOC_SP_MARGIN);
}

/* Every type alone under the whole destination: only Conventional passes. */
static void test_prereloc_type_matrix(void)
{
    for (uint32_t t = 0; t <= 15u; t++) {
        efi_memory_desc_t map[] = { desc(t, LINK, 0x3E000000ULL) };
        bool want = (t == EFI_CONVENTIONAL_MEMORY);
        TEST_ASSERT_TRUE_MESSAGE(want == prereloc(map, 1, SP_FAR),
                                  "only ConventionalMemory allows the stub copy");
    }
}

/* One page of a Loader/BootServices type inside an otherwise free range
 * vetoes the fast path, though efi_check_relocation still accepts it
 * (boot.S fallback copies it caches off). */
static void test_prereloc_one_busy_page_vetoes(void)
{
    static const uint32_t busy[] = {
        EFI_LOADER_CODE, EFI_LOADER_DATA,
        EFI_BOOT_SERVICES_CODE, EFI_BOOT_SERVICES_DATA,
    };
    for (size_t i = 0; i < sizeof(busy) / sizeof(busy[0]); i++) {
        efi_memory_desc_t map[] = {
            desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x800000ULL),
            desc(busy[i], LINK + 0x800000ULL, EFI_PAGE_SIZE),
            desc(EFI_CONVENTIONAL_MEMORY, LINK + 0x801000ULL,
                 0x3E000000ULL - 0x801000ULL),
        };
        TEST_ASSERT_FALSE(prereloc(map, 3, SP_FAR));
        TEST_ASSERT_EQUAL_INT(EFI_RELOC_OK, check(map, 3, LOAD, LINK, FDT));
    }
}

/* Conventional pieces that tile the range pass; a hole fails. */
static void test_prereloc_coverage(void)
{
    efi_memory_desc_t ok[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x1000000ULL),
        desc(EFI_CONVENTIONAL_MEMORY, LINK + 0x1000000ULL, 0x2000000ULL),
    };
    TEST_ASSERT_TRUE(prereloc(ok, 2, SP_FAR));
    efi_memory_desc_t hole[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x1000000ULL),
        desc(EFI_CONVENTIONAL_MEMORY, LINK + 0x1001000ULL, 0x2000000ULL),
    };
    TEST_ASSERT_FALSE(prereloc(hole, 2, SP_FAR));
    TEST_ASSERT_FALSE(prereloc(ok, 0, SP_FAR));
}

/* SP inside the destination, or within the margin of either end, vetoes. */
static void test_prereloc_sp_overlap(void)
{
    efi_memory_desc_t map[] = { desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x3E000000ULL) };
    const uint64_t m = EFI_PRERELOC_SP_MARGIN;
    TEST_ASSERT_TRUE(prereloc(map, 1, SP_FAR));
    TEST_ASSERT_FALSE(prereloc(map, 1, LINK + SIZE / 2));
    TEST_ASSERT_FALSE(prereloc(map, 1, LINK));
    TEST_ASSERT_FALSE(prereloc(map, 1, LINK + SIZE - 16));
    TEST_ASSERT_FALSE(prereloc(map, 1, LINK - m + 16));     /* stack grows into dst */
    TEST_ASSERT_FALSE(prereloc(map, 1, LINK + SIZE + m - 16));
    TEST_ASSERT_TRUE(prereloc(map, 1, LINK - m));
    TEST_ASSERT_TRUE(prereloc(map, 1, LINK + SIZE + m));
    TEST_ASSERT_TRUE(prereloc(map, 1, 0x1000));             /* margin clamps at 0 */
}

static void test_prereloc_rejects_bad_input(void)
{
    efi_memory_desc_t map[] = { desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x3E000000ULL) };
    TEST_ASSERT_FALSE(efi_prereloc_allowed(map, sizeof(map), 16, LINK, SIZE,
                                           SP_FAR, EFI_PRERELOC_SP_MARGIN));
    TEST_ASSERT_FALSE(efi_prereloc_allowed(map, sizeof(map), sizeof(map[0]),
                                           LINK, 0, SP_FAR, EFI_PRERELOC_SP_MARGIN));
    map[0].num_pages = UINT64_MAX / 2;
    TEST_ASSERT_FALSE(prereloc(map, 1, SP_FAR));
}

/* efi_prerelocate on a pre-dirtied buffer: file bytes copied, BSS zero,
 * nothing written before dst or past bss_end. Odd lengths and an
 * unaligned destination exercise the byte tails. */
static uint8_t g_pre_src[1024];
static uint8_t g_pre_dst[1536];

static void prerelocate_case(size_t dst_off, uint64_t file_len,
                             uint64_t bss_off, uint64_t bss_len)
{
    for (size_t i = 0; i < sizeof(g_pre_src); i++) {
        g_pre_src[i] = (uint8_t)(i * 7u + 1u);
    }
    for (size_t i = 0; i < sizeof(g_pre_dst); i++) {
        g_pre_dst[i] = 0xA5;
    }
    efi_prerelocate(g_pre_dst + dst_off, g_pre_src, file_len, bss_off, bss_len);
    for (size_t i = 0; i < dst_off; i++) {
        TEST_ASSERT_EQUAL_HEX8(0xA5, g_pre_dst[i]);
    }
    for (uint64_t i = 0; i < file_len; i++) {
        TEST_ASSERT_EQUAL_HEX8(g_pre_src[i], g_pre_dst[dst_off + i]);
    }
    for (uint64_t i = file_len; i < bss_off; i++) {
        TEST_ASSERT_EQUAL_HEX8(0xA5, g_pre_dst[dst_off + i]);
    }
    for (uint64_t i = bss_off; i < bss_off + bss_len; i++) {
        TEST_ASSERT_EQUAL_HEX8(0x00, g_pre_dst[dst_off + i]);
    }
    for (size_t i = dst_off + bss_off + bss_len; i < sizeof(g_pre_dst); i++) {
        TEST_ASSERT_EQUAL_HEX8(0xA5, g_pre_dst[i]);
    }
}

static void test_prerelocate_copies_and_zeroes_bounded(void)
{
    prerelocate_case(0, 512, 512, 256);     /* kernel shape: BSS right after */
    prerelocate_case(8, 1000, 1008, 333);   /* gap, odd BSS length */
    prerelocate_case(3, 517, 600, 9);       /* unaligned destination */
    prerelocate_case(0, 0, 0, 0);           /* writes nothing */
}

/* A -kernel / kexec boot (this suite) never ran the stub's fast path. */
static void test_prereloc_flag_matches_stub(void)
{
    if (slmos_efi_stub_marker != EFI_STUB_MARKER_RAN) {
        TEST_ASSERT_EQUAL_UINT32(SLMOS_PRERELOCATED_NO, slmos_efi_prerelocated);
    } else {
        TEST_ASSERT_TRUE(slmos_efi_prerelocated == SLMOS_PRERELOCATED_NO ||
                         slmos_efi_prerelocated == SLMOS_PRERELOCATED_DONE);
    }
}

/* Post-EBS re-check: a STUB decision survives only if the final map
 * still allows it; every other decision passes through unchanged. */
static void test_prereloc_final_downgrade(void)
{
    efi_memory_desc_t ok[] = { desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x3E000000ULL) };
    efi_memory_desc_t busy[] = {
        desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x800000ULL),
        desc(EFI_BOOT_SERVICES_DATA, LINK + 0x800000ULL, EFI_PAGE_SIZE),
        desc(EFI_CONVENTIONAL_MEMORY, LINK + 0x801000ULL, 0x3E000000ULL - 0x801000ULL),
    };
    const uint64_t m = EFI_PRERELOC_SP_MARGIN;
    TEST_ASSERT_EQUAL_UINT32(SLMOS_PRERELOC_DECISION_STUB,
        efi_prereloc_final(SLMOS_PRERELOC_DECISION_STUB, ok, sizeof(ok),
                           sizeof(ok[0]), LINK, SIZE, SP_FAR, m));
    TEST_ASSERT_EQUAL_UINT32(SLMOS_PRERELOC_DECISION_DOWNGRADED,
        efi_prereloc_final(SLMOS_PRERELOC_DECISION_STUB, busy, sizeof(busy),
                           sizeof(busy[0]), LINK, SIZE, SP_FAR, m));
    /* efi_exit_boot leaves size 0 if it never succeeded: no coverage. */
    TEST_ASSERT_EQUAL_UINT32(SLMOS_PRERELOC_DECISION_DOWNGRADED,
        efi_prereloc_final(SLMOS_PRERELOC_DECISION_STUB, ok, 0, 0,
                           LINK, SIZE, SP_FAR, m));
    static const uint32_t other[] = {
        SLMOS_PRERELOC_DECISION_NONE, SLMOS_PRERELOC_DECISION_FALLBACK,
        SLMOS_PRERELOC_DECISION_VETOED,
    };
    for (size_t i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
        TEST_ASSERT_EQUAL_UINT32(other[i],
            efi_prereloc_final(other[i], ok, sizeof(ok), sizeof(ok[0]),
                               LINK, SIZE, SP_FAR, m));
        TEST_ASSERT_EQUAL_UINT32(other[i],
            efi_prereloc_final(other[i], busy, sizeof(busy), sizeof(busy[0]),
                               LINK, SIZE, SP_FAR, m));
    }
}

/* SP near the top of the address space must not wrap the window. */
static void test_prereloc_sp_window_overflow(void)
{
    efi_memory_desc_t map[] = { desc(EFI_CONVENTIONAL_MEMORY, LINK, 0x3E000000ULL) };
    TEST_ASSERT_FALSE(prereloc(map, 1, UINT64_MAX - 16));
    TEST_ASSERT_TRUE(prereloc(map, 1, UINT64_MAX - EFI_PRERELOC_SP_MARGIN));
}

/* The test-only veto is never set in a built image (only the QEMU
 * script patches a copy), and decision values stay distinct/non-zero. */
static void test_prereloc_veto_default_and_decision(void)
{
    TEST_ASSERT_EQUAL_HEX64(0, slmos_efi_prereloc_veto[2]);
    if (slmos_efi_stub_marker != EFI_STUB_MARKER_RAN) {
        TEST_ASSERT_EQUAL_UINT32(SLMOS_PRERELOC_DECISION_NONE,
                                 slmos_efi_prereloc_decision);
    }
    TEST_ASSERT_TRUE(SLMOS_PRERELOC_DECISION_NONE != 0);
}

int test_suite_efi_reloc(void)
{
    UnityBegin("test_efi_reloc.c");
    RUN_TEST(test_reloc_ok_conventional_dest);
    RUN_TEST(test_reloc_not_needed_at_link);
    RUN_TEST(test_reloc_ok_bootservices_and_loader_mix);
    RUN_TEST(test_reloc_rejects_runtime_in_dest);
    RUN_TEST(test_reloc_rejects_reserved_acpi_mmio);
    RUN_TEST(test_reloc_rejects_hole_in_dest);
    RUN_TEST(test_reloc_rejects_dest_past_end_of_ram);
    RUN_TEST(test_reloc_rejects_overlap);
    RUN_TEST(test_reloc_rejects_fdt_in_dest);
    RUN_TEST(test_reloc_honours_desc_size_stride);
    RUN_TEST(test_reloc_rejects_overflowing_descriptor);
    RUN_TEST(test_mem_type_free_after_ebs);
    RUN_TEST(test_boot_source_matches_stub_marker);
    RUN_TEST(test_prereloc_type_matrix);
    RUN_TEST(test_prereloc_one_busy_page_vetoes);
    RUN_TEST(test_prereloc_coverage);
    RUN_TEST(test_prereloc_sp_overlap);
    RUN_TEST(test_prereloc_rejects_bad_input);
    RUN_TEST(test_prerelocate_copies_and_zeroes_bounded);
    RUN_TEST(test_prereloc_flag_matches_stub);
    RUN_TEST(test_prereloc_final_downgrade);
    RUN_TEST(test_prereloc_sp_window_overflow);
    RUN_TEST(test_prereloc_veto_default_and_decision);
    return UnityEnd();
}
