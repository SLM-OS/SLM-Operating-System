/*
 * boot_source.h - How SLM-OS was entered (#26).
 *
 * Jetson boots one way: UEFI-direct. The firmware launches slmos.bin
 * as an EFI application. Nothing beyond what UEFI needed for itself has
 * been initialised, and UEFI shuts its own devices down in
 * ExitBootServices, so every driver brings its hardware up from cold
 * (XUSB via xusb_t234_cold.c #1084, PCIe C8 #25, cam_i2c #1235, the
 * GPU via ga10b_cold.c #1088). Until the kexec sunset (#1252, ADR 0018)
 * Jetson could also be entered by kexec from Linux, with peripherals
 * that Linux had left powered; that path is gone, and kernel_main now
 * refuses any Jetson entry other than UEFI (boot_entry_supported()
 * below) before it touches any other hardware.
 *
 * On Tegra234 an access to an unpowered block is answered with an
 * external abort that BL31 turns into "Unhandled Exception in EL3",
 * stopping the board, so a driver must not touch its hardware before
 * bringing it up. The power and clock state can't be asked of BPMP
 * instead: its MRQ_PG / MRQ_CLK state queries report SLM-OS's own
 * requests, not the physical state, and read "off" even for XUSB that
 * Linux left running (measured on jetson-nano-2, 2026-11-03).
 *
 * On every other platform the record is DIRECT (QEMU -kernel, the Pi 5
 * firmware, x86-64 Multiboot2 and the x86 kexec lab harness) or UEFI
 * (QEMU's UEFI path). The QEMU suites use DIRECT to exercise the
 * "not a UEFI boot" arms of the Jetson drivers' guards.
 *
 * The record lives in .data, not .bss: efi_stub_entry() writes it
 * before boot.S copies the image (code + .data) to the link address,
 * and primary_cpu clears .bss afterwards.
 */
#ifndef BOOT_SOURCE_H
#define BOOT_SOURCE_H

#include <stdint.h>
#include <stdbool.h>

enum boot_source {
    /* Loaded directly at the link address: QEMU -kernel, Pi 5
     * firmware, x86-64 multiboot2 (and the x86 kexec lab harness).
     * The default. Refused on Jetson (boot_entry_supported()). */
    BOOT_SOURCE_DIRECT = 1,
    /* Launched as a UEFI application (efi_stub_entry ran). */
    BOOT_SOURCE_UEFI   = 2,
};

/* Defined in kernel/src/main.c, initialised to BOOT_SOURCE_DIRECT. */
extern volatile uint32_t slmos_boot_source;

static inline bool boot_source_is_uefi(void)
{
    return slmos_boot_source == BOOT_SOURCE_UEFI;
}

/*
 * Supported entries (kexec sunset, #1252, ADR 0018). Jetson boots
 * UEFI-direct only: any other record (DIRECT, a direct load such as
 * the former kexec from Linux, or a value that is neither) is refused.
 * Every other platform accepts any entry: DIRECT is QEMU -kernel, the
 * Pi 5 firmware and x86-64 Multiboot2 (including the x86 kexec lab
 * harness), and UEFI is QEMU's UEFI path.
 *
 * boot_entry_supported_on() takes the platform as an argument so the
 * QEMU suite can check the Jetson rule too; boot_entry_supported() is
 * what kernel_main calls for the platform it was built for.
 */
static inline bool boot_entry_supported_on(bool jetson, uint32_t boot_source)
{
    if (!jetson) {
        return true;
    }
    return boot_source == BOOT_SOURCE_UEFI;
}

static inline bool boot_entry_supported(uint32_t boot_source)
{
#if defined(PLATFORM_JETSON_ORIN_NANO)
    return boot_entry_supported_on(true, boot_source);
#else
    return boot_entry_supported_on(false, boot_source);
#endif
}

/*
 * Second record of a UEFI-direct boot, for the boot test only (#1231).
 * efi_stub_entry() writes EFI_STUB_MARKER_RAN at the same point as it
 * writes slmos_boot_source; every other entry path leaves the
 * initialiser. test_boot_source_matches_stub_marker checks that the boot
 * source reads UEFI exactly when the marker says the stub ran, so a stray
 * store to either one fails the test on every boot path instead of being
 * mistaken for the path itself. Drivers keep using boot_source_is_uefi().
 *
 * Defined in kernel/arch/arm64/efi_stub.c (a different object from
 * slmos_boot_source in main.c) and kept in .data by its non-zero
 * initialiser, for the reason given above for slmos_boot_source. Exists
 * only where efi_stub.c is built (not Pi 5, not x86-64).
 */
#define EFI_STUB_MARKER_UNSET 0x534c4d4f53444952ull   /* "SLMOSDIR" */
#define EFI_STUB_MARKER_RAN   0x534c4d4f53554546ull   /* "SLMOSUEF" */
extern volatile uint64_t slmos_efi_stub_marker;

/*
 * Boot timeline (#25): the ARM generic counter (CNTPCT, which counts from
 * SoC reset) at the UEFI stub's entry, right after ExitBootServices, and
 * at kernel_main's entry. Defined in main.c with the value 1 ("not
 * recorded"; also keeps them in .data so the stub's writes survive the
 * relocation copy). A DIRECT boot leaves the two stub stamps at 1.
 */
extern volatile uint64_t slmos_ts_efi_entry;
extern volatile uint64_t slmos_ts_efi_exit;
extern volatile uint64_t slmos_ts_kernel_entry;

/*
 * Set by efi_stub_entry once it has copied the image to the link
 * address and zeroed the BSS with the caches on (#25); boot.S then
 * skips its caches-off copy and BSS clear. Only when
 * efi_prereloc_allowed() said so before ExitBootServices (destination
 * all EfiConventionalMemory, UEFI's stack clear of it) and re-checked
 * on the map ExitBootServices accepted (DOWNGRADED otherwise); else it
 * stays SLMOS_PRERELOCATED_NO and boot.S does both, caches off, as the
 * fallback. Defined in main.c, .data (non-zero initialiser). boot.S
 * reads it as a 32-bit word (efi_prereloc.h).
 */
#include "efi_prereloc.h"
extern volatile uint32_t slmos_efi_prerelocated;
/* Why the flag has its value: SLMOS_PRERELOC_DECISION_* (efi_prereloc.h),
 * written by efi_stub_entry after ExitBootServices, printed by
 * kernel_main. Defined in main.c, .data. */
extern volatile uint32_t slmos_efi_prereloc_decision;
_Static_assert(SLMOS_PRERELOCATED_DONE == 2 && SLMOS_PRERELOCATED_NO == 1,
               "boot.S compares slmos_efi_prerelocated with these values");

static inline uint64_t slmos_read_counter(void)
{
#if defined(__aarch64__)
    uint64_t v;
    __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v) :: "memory");
    return v;
#else
    return 0;
#endif
}

#endif /* BOOT_SOURCE_H */
