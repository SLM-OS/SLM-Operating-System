/*
 * boot.S - SLM-OS entry point for ARM64
 *
 * This is the first code executed when the kernel is loaded.
 *
 * For QEMU: Loads at 0x40000000 with x0 = DTB address
 * For Jetson: Loaded by UEFI at runtime-determined address with x0 = DTB address
 * For Pi 5: Loaded at 0x80000 by firmware with x0 = DTB address
 *
 * Entry conditions:
 *   - x0 = DTB address (preserved and passed to kernel_main)
 *   - EL1 or EL2 exception level
 *   - MMU disabled
 *   - Caches disabled
 *   - SP undefined
 */

#include "efi_prereloc.h"
#include "boot_ssh_layout.h"

.section .text.boot
.global _start
.global real_start

#if !defined(PLATFORM_RASPI5)
/*
 * ARM64 Linux Image Header with PE/COFF stub
 *
 * This header is required for UEFI boot on ARM64 (Jetson, etc.).
 * UEFI requires PE/COFF format, so we include a minimal PE header.
 * Format follows Linux kernel's arch/arm64/kernel/efi-header.S
 *
 * PE/COFF requires "MZ" at offset 0, and PE header pointer at offset 0x3C.
 * UEFI reads AddressOfEntryPoint from PE header to find the actual start.
 *
 * For direct boot (QEMU -kernel binary), the first instruction must be
 * executable. The ccmp instruction encodes to bytes "MZ.." satisfying both
 * PE/COFF magic requirement and ARM64 executable requirement.
 *
 * NOTE: Pi 5 does not use this header - see PLATFORM_RASPI5 section below.
 */
_start:
    /*
     * This instruction encodes to 0xfa405a4d = bytes "MZ@." in little-endian.
     * It's a conditional compare that does nothing useful but is harmless.
     * This satisfies PE/COFF "MZ" signature while being valid ARM64 code.
     */
    ccmp    x18, #0, #0xd, pl   /* code0: PE/COFF "MZ" magic + harmless NOP */
    b       real_start          /* code1: branch to actual entry point */
    .quad   0                   /* text_offset: load offset (0 = any 2MB aligned) */
    .quad   _kernel_size        /* image_size: memory the image uses from its
                                 * load address, .bss and the boot stack
                                 * included, up to __kernel_end (as Linux's
                                 * _end - _text). A loader must leave it free:
                                 * kexec-tools, which the former Jetson kexec
                                 * boot used, places the DTB at the first
                                 * free page above image_base + image_size;
                                 * with the file size here the DTB landed
                                 * below __kernel_end (#1244). UEFI does not
                                 * read this field (it uses SizeOfImage). */
    .quad   0x0a                /* flags: LE kernel, 4KB pages, anywhere in RAM */
    .quad   0                   /* res2: reserved */
    .quad   0                   /* res3: reserved */
    .quad   0                   /* res4: reserved */
    .ascii  "ARM\x64"           /* magic: ARM64 image magic */
    .long   pe_header - _start  /* PE header offset */

    /*
     * Minimal PE/COFF header for UEFI
     */
    .align  3
pe_header:
    .ascii  "PE\0\0"            /* PE signature */
    .short  0xaa64              /* Machine: ARM64 */
    .short  2                   /* NumberOfSections */
    .long   0                   /* TimeDateStamp */
    .long   0                   /* PointerToSymbolTable */
    .long   0                   /* NumberOfSymbols */
    .short  section_table - optional_header  /* SizeOfOptionalHeader */
    .short  0x206               /* Characteristics: EXECUTABLE_IMAGE | LINE_NUMS_STRIPPED */

optional_header:
    .short  0x20b               /* PE32+ magic */
    .byte   0x02                /* MajorLinkerVersion */
    .byte   0x14                /* MinorLinkerVersion */
    .long   _kernel_code_size   /* SizeOfCode — code + rodata only */
    .long   _kernel_data_size   /* SizeOfInitializedData — initialized .data */
    .long   0                   /* SizeOfUninitializedData — .bss handled via .data VirtualSize delta */
    .long   0x10000             /* AddressOfEntryPoint (64KB, where real_start will be) */
    .long   0x10000             /* BaseOfCode (64KB) */

    .quad   _start              /* ImageBase - preferred load address = link
                                 * address (0x80000000 Jetson, 0x40000000
                                 * QEMU virt). UEFI may load elsewhere; the
                                 * EFI path in this file copies the image to
                                 * the link address after ExitBootServices. */
    .long   0x10000             /* SectionAlignment (64KB, like Linux) */
    .long   0x200               /* FileAlignment (512 bytes) */
    .short  0                   /* MajorOperatingSystemVersion */
    .short  0                   /* MinorOperatingSystemVersion */
    .short  1                   /* MajorImageVersion */
    .short  0                   /* MinorImageVersion */
    .short  0                   /* MajorSubsystemVersion */
    .short  0                   /* MinorSubsystemVersion */
    .long   0                   /* Win32VersionValue */
    .long   _kernel_size        /* SizeOfImage — highest VA = _kernel_size
                                 * (headers VA 0..0x10000, .text 0x10000..data_va,
                                 *  .data data_va..data_va+data_vsz = _kernel_size). */
    .long   0x10000             /* SizeOfHeaders (64KB, like Linux) */
    .long   0                   /* CheckSum */
    .short  0xa                 /* Subsystem: EFI_APPLICATION */
    .short  0                   /* DllCharacteristics */
    .quad   0                   /* SizeOfStackReserve */
    .quad   0                   /* SizeOfStackCommit */
    .quad   0                   /* SizeOfHeapReserve */
    .quad   0                   /* SizeOfHeapCommit */
    .long   0                   /* LoaderFlags */
    .long   6                   /* NumberOfRvaAndSizes */

    /* Data directories (6 entries, all zero) */
    .quad   0                   /* Export Table */
    .quad   0                   /* Import Table */
    .quad   0                   /* Resource Table */
    .quad   0                   /* Exception Table */
    .quad   0                   /* Certificate Table */
    .quad   0                   /* Base Relocation Table */

section_table:
    /*
     * .text — code + rodata. RX only (no MEM_WRITE). Modern UEFI
     * enforces W^X, so anything marked executable is mapped
     * read-only regardless of MEM_WRITE; splitting .text from .data
     * lets .data actually get RW without losing execute on .text.
     */
    .ascii  ".text\0\0\0"       /* Name (8 bytes) */
    .long   _kernel_code_size   /* VirtualSize */
    .long   0x10000             /* VirtualAddress (64KB) */
    .long   _kernel_code_size   /* SizeOfRawData */
    .long   0x10000             /* PointerToRawData (64KB) */
    .long   0                   /* PointerToRelocations */
    .long   0                   /* PointerToLineNumbers */
    .short  0                   /* NumberOfRelocations */
    .short  0                   /* NumberOfLineNumbers */
    .long   0x60000020          /* Characteristics: CNT_CODE | MEM_READ | MEM_EXECUTE */

    /*
     * .data — initialized data + BSS + stack. RW, no execute.
     *
     * SizeOfRawData covers only the initialized portion
     * (__data_start..__data_end). VirtualSize extends through
     * __kernel_end so UEFI zero-fills the BSS and stack range when
     * mapping .data into memory — which both (a) preserves the
     * initial values of globals without requiring an explicit copy
     * pass, and (b) maps the BSS range as RW-NX so primary_cpu's
     * zero-fill loop doesn't fault against UEFI's W^X policy.
     */
    .ascii  ".data\0\0\0"       /* Name (8 bytes) */
    .long   _kernel_data_virtual_size  /* VirtualSize — includes BSS + stack */
    .long   _kernel_data_va     /* VirtualAddress */
    .long   _kernel_data_size   /* SizeOfRawData — initialized portion only */
    .long   _kernel_data_file   /* PointerToRawData */
    .long   0                   /* PointerToRelocations */
    .long   0                   /* PointerToLineNumbers */
    .short  0                   /* NumberOfRelocations */
    .short  0                   /* NumberOfLineNumbers */
    .long   0xc0000040          /* Characteristics: CNT_INITIALIZED_DATA | MEM_READ | MEM_WRITE */

    /*
     * Pad to 64KB (0x10000) to match SizeOfHeaders.
     * This ensures real_start is at file offset 0x10000.
     */
    .align  16
    .space  0x10000 - (. - _start)

real_start:

#else /* PLATFORM_RASPI5 */

/*
 * Pi 5 Raw Binary Entry Point
 *
 * Pi 5 firmware loads at 0x80000 and jumps to the first byte. No
 * header needed for normal boot.
 *
 * NOTE: a Linux ARM64 image header here was tested as part of #414
 * (hypothesis: firmware does fuller peripheral init for "recognised
 * Linux" kernels, which would explain EMMC2 reachability from Linux
 * but not SLM-OS). Result on EEPROM `pieeprom-2024-09-23.bin`:
 *
 *   - With flags=0x0a (any-load) + text_offset=0: firmware relocates
 *     the kernel to 0x200000. Kernel mostly survives via PC-relative
 *     boot code, but absolute references (linker symbols, smp_boot.S
 *     literals) point into pre-kernel memory and produce silent
 *     corruption. As a side observation, `pcie1` link training fails
 *     in this mode — the only confirmed peripheral-behavior change
 *     across all #414 tests, but it's a regression not a fix.
 *
 *   - With flags=0 + text_offset=0x80000 (force load at 0x80000):
 *     kernel boots cleanly to shell, all peripherals work as on the
 *     headerless build — and EMMC2 still hangs identically. The Linux
 *     header alone does NOT trigger any EMMC2-relevant firmware path.
 *
 * The earlier reversion comment in this file blamed PSCI secondaries
 * landing at `_start`. That diagnosis was wrong: `kernel/sched/smp.c`
 * passes `secondary_entry` (in smp_boot.S) as the PSCI entry point.
 * The original failure was the relocation issue described above.
 *
 * See `findings/2026-04-26-emmc2-followups.md` (firmware-RE repo) for
 * the full cross-test summary and the surviving open hypotheses.
 */
_start:
real_start:

#endif /* PLATFORM_RASPI5 */


#if !defined(PLATFORM_RASPI5)
    /*
     * EFI Boot Detection
     *
     * When launched as a UEFI application, UEFI calls this entry with:
     *   x0 = EFI_HANDLE (image handle)
     *   x1 = EFI_SYSTEM_TABLE* (system table pointer)
     *
     * When loaded directly (QEMU -kernel; on Jetson any non-UEFI loader,
     * which kernel_main refuses with an "unsupported entry" line, #1252):
     *   x0 = DTB pointer
     *   x1 = 0 or undefined
     *
     * Detect EFI by checking if x1 points to a valid EFI_SYSTEM_TABLE
     * (signature "IBI SYST" = 0x5453595320494249 at the start).
     * If EFI: call efi_stub_entry() which handles ExitBootServices,
     *         disables MMU, and returns the DTB pointer in x0.
     * If direct: x0 already contains the DTB pointer, continue normally.
     */
    cbz     x1, .Lnot_efi              /* x1 == NULL → definitely not EFI */
    /*
     * Known direct-vs-EFI handshake risk: this `ldr` blindly trusts
     * x1. A predecessor passing x1 = some non-NULL non-EFI pointer
     * (stale register state from a non-UEFI loader, etc.)
     * faults here before VBAR_EL1 is installed, so the abort is fatal
     * with no diagnostic. DAIF.A is set by the kernel entry above so
     * this would surface as a synchronous fault rather than an SError
     * storm, but neither path has an installed handler at this point.
     * Accepted: direct loaders must pass x1 = 0 if they don't intend
     * the EFI handshake. UEFI launches always pass a real
     * EFI_SYSTEM_TABLE here.
     */
    ldr     x10, =0x5453595320494249    /* EFI_SYSTEM_TABLE_SIGNATURE */
    ldr     x11, [x1]                   /* Read first 8 bytes at x1 */
    cmp     x10, x11
    b.ne    .Lnot_efi                   /* Signature mismatch → direct load */

    /*
     * EFI boot detected. x0=handle, x1=system_table.
     * UEFI provides a valid stack, so we can call C code directly.
     *
     * Save the firmware's LR/FP: if efi_stub_entry() decides the
     * relocation below is unsafe it returns EFI_STUB_ABORT without
     * calling ExitBootServices, and we return EFI_LOAD_ERROR to the
     * firmware so it moves on to the next boot option instead of
     * hanging the board.
     *
     * Arguments (see efi_stub_entry):
     *   x2 = load base (runtime address of _start, PC-relative)
     *   x3 = link base (link-time address of _start, from the literal
     *        pool — UEFI applies no relocations, so the literal keeps
     *        its link-time value wherever the image was loaded)
     *   x4 = SizeOfImage (_kernel_size)
     */
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    adr     x2, _start
    ldr     x3, =_start
    ldr     x4, =_kernel_size
    bl      efi_stub_entry
    cmn     x0, #1                      /* x0 == EFI_STUB_ABORT (~0)? */
    b.ne    .Lefi_continue
    ldp     x29, x30, [sp], #16
    mov     x0, #1                      /* EFI_LOAD_ERROR = */
    orr     x0, x0, #(1 << 63)          /*   EFI_ERROR_BIT | 1 */
    ret

.Lefi_continue:
    /* x0 = DTB pointer (or NULL). ExitBootServices is done, and the
     * loaded image, the link-address destination and the DTB have
     * been cleaned to the PoC by VA. The UEFI stack is abandoned from
     * here (primary_cpu sets the SLM-OS stack): nothing below loads
     * from or stores to it, because once the MMU is off those
     * accesses would bypass the caches.
     *
     * Mask IRQ/FIQ/SError now. SLM-OS owns the machine after
     * ExitBootServices, and the early VBAR_EL2 handler is installed
     * but nothing below expects an interrupt. Debug (D) is left
     * unmasked so planted `brk` probes still fire (DAIF.D masks BRK
     * — see docs/archive/investigations/jetson-uefi-direct-result.md
     * §5a). primary_cpu masks all four again for the direct path.
     */
    msr     daifset, #0x7
    mov     x19, x0                     /* DTB, callee-saved */

    /*
     * Turn the MMU and caches off (M, C, I) in the regime UEFI left
     * active, then invalidate that regime's TLB:
     *   EL1                  -> SCTLR_EL1, TLBI VMALLE1
     *   EL2, HCR_EL2.E2H=1   -> SCTLR_EL1 (aliases SCTLR_EL2 under
     *                           VHE), TLBI VMALLE1
     *   EL2, HCR_EL2.E2H=0   -> SCTLR_EL2, TLBI ALLE2. Jetson UEFI
     *                           v36.4.7 runs here (HCR_EL2=0x88000000);
     *                           SCTLR_EL1 is a separate, dormant
     *                           register in this regime, and writing it
     *                           would leave the MMU on.
     */
    mrs     x9, CurrentEL
    cmp     x9, #8
    b.ne    .Lefi_mmu_off_el1
    mrs     x9, hcr_el2
    tbnz    x9, #34, .Lefi_mmu_off_el1  /* E2H=1: EL1 names alias EL2 */
    mrs     x9, sctlr_el2
    bic     x9, x9, #(1 << 0)           /* M */
    bic     x9, x9, #(1 << 2)           /* C */
    bic     x9, x9, #(1 << 12)          /* I */
    msr     sctlr_el2, x9
    isb
    tlbi    alle2
    b       .Lefi_mmu_off_done
.Lefi_mmu_off_el1:
    mrs     x9, sctlr_el1
    bic     x9, x9, #(1 << 0)           /* M */
    bic     x9, x9, #(1 << 2)           /* C */
    bic     x9, x9, #(1 << 12)          /* I */
    msr     sctlr_el1, x9
    isb
    tlbi    vmalle1
.Lefi_mmu_off_done:
    dsb     nsh
    ic      iallu
    dsb     nsh
    isb

    /*
     * Relocate to the link address.
     *
     * The kernel is linked to run with PA == link address (QEMU's
     * -kernel loads it there). UEFI loads the PE image wherever it likes and,
     * with no .reloc section, patches nothing.
     *
     * Primary path (#25): efi_stub_entry has already copied the
     * file-backed part of the image to the link address and zeroed the
     * BSS with UEFI's caches on, and set slmos_efi_prerelocated to
     * SLMOS_PRERELOCATED_DONE; nothing is copied here and primary_cpu
     * skips its BSS clear. The stub takes that path only when every
     * memory-map descriptor under the destination is
     * EfiConventionalMemory and UEFI's stack is clear of it
     * (efi_prereloc_allowed).
     *
     * Fallback (flag SLMOS_PRERELOCATED_NO): copy the file-backed part
     * (code, rodata, initialized data) here, caches off, and
     * primary_cpu zeroes the BSS. efi_stub_entry has checked against
     * the UEFI memory map that the destination is OS-owned RAM after
     * EBS and does not overlap the source or the DTB.
     *
     * Runs with the MMU off, so every access is Device-nGnRnE and goes
     * straight to DRAM (the C side cleaned both ranges): keep the copy
     * 16-byte aligned (both bases are 64 KB aligned and
     * _kernel_file_size ends on a 512-byte boundary). The I-cache is
     * invalidated afterwards so no stale lines for the destination
     * survive from UEFI's use of that memory. The D-side lines for the
     * destination are invalidated by VA in mmu_enable, after the last
     * caches-off store (#1197).
     */
    adr     x1, _start                  /* src: where UEFI loaded us */
    ldr     x2, =_start                 /* dst: link address */
    cmp     x1, x2
    b.eq    .Lefi_relocated             /* already at link address */
    /* Primary path: the stub already copied (see above). */
    adrp    x9, slmos_efi_prerelocated
    ldr     w9, [x9, :lo12:slmos_efi_prerelocated]
    cmp     w9, #SLMOS_PRERELOCATED_DONE
    b.eq    .Lefi_copy_done
    ldr     x3, =_kernel_file_size
    add     x3, x1, x3                  /* src end */
.Lefi_copy:
    ldp     x4, x5, [x1], #16
    stp     x4, x5, [x2], #16
    cmp     x1, x3
    b.lo    .Lefi_copy
#if !defined(PLATFORM_RASPI5)
    /*
     * #1400: the image just copied was the only relocation source, so
     * the loaded image's slmos_boot_ssh still holds the SSH host key and
     * user file the stub read. Zero its file bytes (the headers stay);
     * the copy at the link address is the one the kernel takes. adrp is
     * PC-relative and this code still runs in the loaded image, so x1 is
     * that image's record. Caches off: each store goes straight to DRAM.
     * kernel_main reads the range back before the PMM can hand it out
     * (boot_ssh_loaded_copy_check).
     */
    adrp    x1, slmos_boot_ssh
    add     x1, x1, :lo12:slmos_boot_ssh
    add     x3, x1, #BOOT_SSH_REC_SIZE
    add     x1, x1, #BOOT_SSH_REC_DATA_OFF
.Lefi_ssh_wipe:
    str     xzr, [x1], #8
    cmp     x1, x3
    b.lo    .Lefi_ssh_wipe
#endif
.Lefi_copy_done:
    dsb     sy
    ic      iallu
    dsb     sy
    isb
    ldr     x9, =.Lefi_relocated        /* link address of the label */
    br      x9                          /* continue in the copy */

.Lefi_relocated:
    /* Now executing at the link address. */
#if defined(PLATFORM_JETSON_ORIN_NANO)
    /* Re-point the early diagnostic vectors at the copy so a fault
     * from here to primary_cpu is reported by the relocated handler
     * (whose BSS fault slot is the one the kernel will see). EL2
     * only — matches the gate in efi_stub_entry. */
    mrs     x9, CurrentEL
    cmp     x9, #8
    b.ne    1f
    adr     x9, jetson_early_vbar_el2
    msr     vbar_el2, x9
    isb
1:
#endif
    mov     x0, x19
    mov     x1, xzr

.Lnot_efi:
#endif /* !PLATFORM_RASPI5 */

    /*
     * Early debug: Write characters to UART to confirm we reached real_start.
     *
     * NOTE: On Jetson, early UART access caused RAS errors on the removed
     * kexec entry because peripheral clocks/power were not configured
     * (#1252). Early debug stays skipped for Jetson; C code UART
     * initialization is relied on instead.
     *
     * QEMU PL011: 0x09000000 - works immediately, no clock setup needed.
     * Pi 5 PL011: 0x1F00030000 - via RP1, should work after firmware init.
     */
#if defined(PLATFORM_QEMU_VIRT)
    ldr     x10, =0x09000000        /* QEMU PL011 base */
    mov     w11, #'S'               /* 'S' for Start */
    str     w11, [x10]              /* Write to THR */
    mov     w11, #'\n'
    str     w11, [x10]
#elif defined(PLATFORM_RASPI5)
    /*
     * Pi 5 enters from firmware in EL2. SLM-OS stays at EL2 with VHE
     * (HCR_EL2.E2H=1) so hardware IRQs route through VBAR_EL2 — the
     * path Linux on Pi 5 uses and Pi firmware actually validates.
     * NS-EL1 IRQ delivery on BCM2712 / GIC-400 is broken regardless
     * of which timer PPI is selected (see #672, #683, and
     * docs/archive/plans/pi5-el2-vhe-plan.md).
     *
     * If firmware ever delivers SLM-OS at EL1 (the b.ne branch
     * below), boot continues at EL1 — VHE redirection doesn't apply
     * but the kernel still works because all the _EL1 register
     * writes target the same registers they always have. Hardware
     * IRQs won't deliver in that case (#683 wedge), but boot reaches
     * the shell.
     */

    /* Check current exception level */
    mrs     x10, CurrentEL

#if defined(PI5_IRQ_DIAG)
    /*
     * Phase 1a: EL2 register snapshot for issue #99.
     *
     * Writes diagnostic values to NC region at 0xFFE0FF00..+0x50. MMU
     * is not yet enabled here, so the CPU uses nGnRnE attributes and
     * these writes hit DRAM directly; after MMU enable, the NC mapping
     * exposes them back. Layout must match `struct diag_el2_snapshot`
     * in kernel/include/diag_pi5.h.
     *
     * Scratch: x15 (snapshot base), x16-x17 (values). Preserve x10
     * which holds CurrentEL from the mrs above.
     */
    mov     x15, #0xFF00
    movk    x15, #0xFFE0, lsl #16           /* x15 = 0xFFE0FF00 */

    str     x10, [x15, #0x18]               /* [+0x18] = CurrentEL at entry */

    mrs     x16, midr_el1
    str     x16, [x15, #0x20]               /* [+0x20] = MIDR_EL1 */
    mrs     x16, id_aa64pfr0_el1
    str     x16, [x15, #0x28]               /* [+0x28] = ID_AA64PFR0_EL1 */
#endif

    /*
     * Re-read CurrentEL into x10 immediately before the gate. The
     * `mrs x10, CurrentEL` above is far enough away that any future
     * code added between (e.g. another diagnostic block, additional
     * EL2 setup) could clobber x10 silently. A fresh read here is
     * a couple of bytes and makes the gate robust to refactors.
     */
    mrs     x10, CurrentEL
    cmp     x10, #8                 /* EL2 = 0b1000 (CurrentEL bits [3:2] = 2) */
    b.ne    .Lpi5_post_el2          /* Already at EL1 — skip EL2/VHE setup */

    /* We're at EL2. Stay at EL2 with VHE enabled. */

#if defined(PI5_IRQ_DIAG)
    /* HCR_EL2 pre-our-write (still in EL2 here, so mrs is legal). */
    mrs     x16, hcr_el2
    str     x16, [x15, #0x00]               /* [+0x00] = HCR_EL2 pre */
#endif

    /*
     * Clear the system-register trap mask so that VHE-redirected
     * `*_EL1` accesses below (sctlr_el1, cpacr_el1) don't trap to
     * EL2 with no handler installed. Pi 5 firmware enters with
     * unknown HSTR_EL2 contents; explicit zero is safer than
     * inheriting the firmware default.
     */
    msr     hstr_el2, xzr

    /*
     * CNTHCTL_EL2 — bits 0+1 = 3. Under E2H=0 (current state) the
     * bits are EL1PCTEN/EL1PCEN; under E2H=1 (post-flip) the same
     * positions are EL0PCTEN/EL0PCEN. Value 3 is correct under both
     * layouts, so the write target is unambiguous.
     *
     * EMPIRICAL: this pre-flip write is load-bearing. Removing it
     * silently wedges pi-5-2 with zero UART output (verified by
     * bisect during PR #685 review-fix iteration). The post-flip
     * CNTHCTL_EL2 write further down is NOT sufficient on its own.
     * Root cause not yet identified — possible candidates: code
     * between here and the E2H flip implicitly reads CNTPCT_EL0 or
     * CNTP_*_EL0 (compiler-emitted, runtime-support, or speculative
     * fetches) at a moment where lower-EL access bits matter; or
     * Pi 5 firmware self-hosts CNTHCTL_EL2 in a state that needs
     * to be cleared before the GIC config sequence below. Until
     * the root cause is pinned, do NOT remove this write.
     */
    mov     x10, #3
    msr     cnthctl_el2, x10
    msr     cntvoff_el2, xzr        /* No virtual offset */

    /*
     * Configure GIC-400 interrupt groups from EL2.
     *
     * The Pi 5 firmware loads the kernel without running Circle's armstub8.S,
     * so the GIC group registers (GICD_IGROUPR) may default to 0 (Group 0).
     * Group 0 interrupts signal as FIQ, not IRQ. EL1 code unmasks IRQ (DAIF-I)
     * but not FIQ, so interrupts are never delivered.
     *
     * Fix: set all interrupts to Group 1 (signaled as IRQ to non-secure EL1).
     * Also enable both groups in the distributor and configure the CPU interface
     * to deliver Group 1 as IRQ. This mirrors what armstub8.S does from EL3.
     *
     * GIC-400 base addresses (from device tree):
     *   GICD: 0x107FFF9000
     *   GICC: 0x107FFFA000
     */
    ldr     x10, =0x107FFF9000      /* GICD base */

    /* Read GICD_TYPER to get number of interrupt lines */
    ldr     w11, [x10, #0x004]      /* GICD_TYPER */
    and     w11, w11, #0x1F         /* ITLinesNumber field */
    add     w11, w11, #1            /* Number of 32-IRQ groups */

#if defined(PI5_IRQ_DIAG)
    /* Snapshot GICD_IGROUPR[0] pre-our-write. */
    ldr     w16, [x10, #0x080]
    str     x16, [x15, #0x48]               /* [+0x48] = IGROUPR[0] pre */
    /* Snapshot GICD_CTLR pre-our-write (saved again into w14 below for
     * legacy reasons; keep both paths so the existing code is untouched). */
    ldr     w16, [x10, #0x000]
    str     x16, [x15, #0x30]               /* [+0x30] = GICD_CTLR pre */
#endif

    /* Set all GICD_IGROUPR registers to 0xFFFFFFFF (all Group 1).
     * Hoist `mvn w14, wzr` out of the loop — the all-ones constant
     * is invariant per iteration; one move out, one store in. */
    mov     x12, x10
    add     x12, x12, #0x080       /* GICD_IGROUPR0 offset */
    mov     w13, #0
    mvn     w14, wzr               /* w14 = 0xFFFFFFFF (all Group 1) */
.Lgroup_loop:
    str     w14, [x12, x13, lsl #2]
    add     w13, w13, #1
    cmp     w13, w11
    b.lt    .Lgroup_loop

#if defined(PI5_IRQ_DIAG)
    /*
     * Load-bearing readback: on GICv2 with Security Extensions,
     * non-secure writes to GICD_IGROUPR cannot promote interrupts
     * from Group 0 to Group 1. If this readback returns 0 (or anything
     * other than 0xFFFFFFFF), the writes we just did were no-ops and
     * the FIQ hypothesis for #99 is confirmed.
     */
    dsb     sy
    ldr     w16, [x10, #0x080]
    str     x16, [x15, #0x40]               /* [+0x40] = IGROUPR[0] post-readback */
#endif

    /* Read GICD_CTLR before we modify it (to see what TF-A left) */
    ldr     w14, [x10, #0x000]      /* Save original GICD_CTLR in w14 */

    /* Enable Group 0 and Group 1 in distributor */
    mov     w11, #3                 /* EnableGrp0 | EnableGrp1 (non-secure: only bit 0 effective) */
    str     w11, [x10, #0x000]      /* GICD_CTLR */

    /* Configure CPU interface */
    ldr     x10, =0x107FFFA000      /* GICC base */

#if defined(PI5_IRQ_DIAG)
    /* Snapshot GICC_CTLR pre-our-write. */
    ldr     w16, [x10, #0x000]
    str     x16, [x15, #0x38]               /* [+0x38] = GICC_CTLR pre */
#endif

    mov     w11, #0xFF
    str     w11, [x10, #0x004]      /* GICC_PMR = 0xFF (allow all) */
    /* Enable Group 0+1 with bypass disable bits.
     * AckCtl (bit 2) removed — it interferes with TF-A's Group 0 handling. */
    ldr     w11, =0x1E3             /* EnableGrp0+1, bypass disables, no AckCtl */
    str     w11, [x10, #0x000]      /* GICC_CTLR */

    /*
     * Configure PCIe→MIP→GIC interrupt path from EL2 (writes to RC
     * and MIP registers require EL2 on BCM2712).
     */

    /* MSI-X enable in RP1 PCIe config (via RC EXT_CFG at +0x8000) */
    ldr     x10, =0x1000129000     /* EXT_CFG_INDEX */
    str     wzr, [x10]             /* bus=0, devfn=0 */
    dsb     sy
    ldr     x10, =0x10001280B0     /* EXT_CFG_DATA + 0xB0 (MSI-X cap) */
    ldr     w11, [x10]
    orr     w11, w11, #(1 << 31)   /* Enable (bit 15 of upper 16) */
    bic     w11, w11, #(1 << 30)   /* Clear Function Mask */
    str     w11, [x10]
    dsb     sy

    /* RC BAR3 → MIP0 routing (BAR1 is used by firmware for RP1 MMIO).
     * Linux uses BAR3 for MSI-X inbound capture — confirmed by register dump.
     * PCI address 0xFF_FFFFF000 (device tree value, NOT Circle's 0x0F). */
    ldr     x10, =0x100012403C     /* BAR3_CONFIG_LO */
    ldr     w11, =0xFFFFF01C       /* addr=0xFFFFF000, size=4KB */
    str     w11, [x10]
    ldr     x10, =0x1000124040     /* BAR3_CONFIG_HI */
    mov     w11, #0xFF             /* PCI addr hi = 0xFF (from DT, confirmed by Linux) */
    str     w11, [x10]
    ldr     x10, =0x10001240BC     /* UBUS_BAR3_REMAP */
    ldr     w11, =0x00130001       /* → MIP0 at 0x00130000, access_en=1 */
    str     w11, [x10]
    ldr     x10, =0x10001240C0     /* UBUS_BAR3_REMAP_HI */
    mov     w11, #0x10             /* → 0x10_00130000 */
    str     w11, [x10]
    dsb     sy

    /* Set MISC_CTRL bits that Linux sets (may be needed for BAR3 matching) */
    ldr     x10, =0x1000124008     /* MISC_CTRL */
    ldr     w11, [x10]             /* Read current value */
    orr     w11, w11, #(1 << 12)   /* SCB_ACCESS_EN */
    orr     w11, w11, #(1 << 13)   /* CFG_READ_UR_MODE */
    orr     w11, w11, #(1 << 17)   /* RCB_MPS */
    str     w11, [x10]
    dsb     sy

    /* MIP0: unmask UART0 (vec 25), mask VPU, edge-triggered */
    mvn     w11, wzr
    ldr     x10, =0x1000130040     /* MASKL_HOST */
    mov     w12, w11
    bic     w12, w12, #(1 << 25)
    str     w12, [x10]
    ldr     x10, =0x1000130050     /* MASKH_HOST */
    str     w11, [x10]
    ldr     x10, =0x1000130060     /* MASKL_VPU */
    str     w11, [x10]
    ldr     x10, =0x1000130070     /* MASKH_VPU */
    str     w11, [x10]
    ldr     x10, =0x1000130020     /* CFGL_HOST */
    str     w11, [x10]
    ldr     x10, =0x1000130030     /* CFGH_HOST */
    str     w11, [x10]
    dsb     sy

    /*
     * Enable VHE (Virtualization Host Extensions) and stay at EL2.
     *
     * HCR_EL2 bits we set:
     *   E2H (bit 34): redirect _EL1 register names to _EL2 equivalents
     *                 with EL1 layout. Lets the existing kernel ABI
     *                 (SCTLR_EL1, TTBR0_EL1, MAIR_EL1, VBAR_EL1, etc.)
     *                 keep working from EL2h.
     *   TGE (bit 27): general exceptions trap to EL2 — important so
     *                 userspace SVC etc. reaches us at EL2 via
     *                 VBAR_EL2 + 0x400 (lower-EL AArch64 sync).
     *   RW  (bit 31): EL1/lower ELs are AArch64 (no AArch32 support).
     *
     * Unconditional overwrite (matches the Jetson EL2 block below).
     * An earlier draft of this PR used a read-modify-write to
     * preserve firmware bits, but pi-5-1 boots silently wedged with
     * RMW while pi-5-2 worked, suggesting at least one Pi 5 firmware
     * variant leaves a problematic bit set (VM=1 stage-2 enable,
     * IMO/FMO trap bits, ...). Unconditional overwrite ensures the
     * resulting HCR_EL2 is exactly what the kernel wants — the only
     * bits we depend on are the three we set.
     *
     * ISB after the write is required for E2H to take effect for
     * register-name redirection (ARM ARM D5.2.1 — change to E2H is
     * context-synchronizing only after ISB).
     */
    ldr     x10, =((1 << 34) | (1 << 31) | (1 << 27))   /* E2H | RW | TGE */
    msr     hcr_el2, x10
    isb

#if defined(PI5_IRQ_DIAG)
    /* Snapshot HCR_EL2 after the write. */
    mrs     x16, hcr_el2
    str     x16, [x15, #0x08]               /* [+0x08] = HCR_EL2 post */

    /* Mark the snapshot valid so the shell can distinguish "never ran
     * EL2 block" from "ran but all zeros". */
    mov     x16, #0x5EE1
    movk    x16, #0x5EE1, lsl #16
    movk    x16, #0x5EE1, lsl #32
    movk    x16, #0x5EE1, lsl #48
    str     x16, [x15, #0x50]               /* [+0x50] = DIAG_EL2_MAGIC */

    /*
     * Zero the per-CPU exception counters (0xFF60..0xFFDF, 128 bytes)
     * and the FIQ trace (0xFFE0..0xFFEF, 16 bytes). NC memory at a
     * fixed physical address is not cleared on power cycle, so without
     * this the counters read as whatever DRAM happened to hold.
     * Primary CPU only — secondary CPUs must not wipe the primary's
     * collected counts.
     */
    mov     x16, #0xFF60
    movk    x16, #0xFFE0, lsl #16           /* x16 = 0xFFE0FF60 */
    mov     x17, #18                         /* 18 × 8 = 144 bytes */
.Ldiag_zero_loop:
    str     xzr, [x16], #8
    subs    x17, x17, #1
    b.ne    .Ldiag_zero_loop
    dsb     sy
#endif

    /*
     * CNTHCTL_EL2 — allow lower ELs access to physical timer and
     * counter. With E2H=1, the layout is EL1 CNTKCTL: bits 0/1 are
     * EL0PCTEN/EL0PCEN. Programmed post-E2H so the write hits the
     * register under the EL1-CNTKCTL semantics that apply at runtime.
     */
    mov     x10, #3
    msr     cnthctl_el2, x10

#if defined(PI5_IRQ_DIAG)
    str     x10, [x15, #0x10]               /* [+0x10] = CNTHCTL_EL2 as written */
#endif

    /*
     * Enable FP/SIMD. Under E2H=1, `msr cpacr_el1, x` redirects to
     * CPTR_EL2 with the EL1 CPACR layout — bits [21:20] = FPEN.
     */
    mov     x10, #(3 << 20)
    msr     cpacr_el1, x10

    /*
     * SCTLR_EL1 safe initial value (Circle's startup64.S baseline).
     * Under E2H=1 this redirects to SCTLR_EL2 with the EL1 layout —
     * MMU/cache disabled here; vmm_init enables them later.
     */
    mov     x10, #0x0800
    movk    x10, #0x30d0, lsl #16
    msr     sctlr_el1, x10
    isb

    /*
     * No eret — we stay at EL2h. Fall through to the rest of
     * primary_cpu, which will install VBAR (writing vbar_el1
     * redirects to VBAR_EL2), enable MMU via vmm_init, and start
     * the scheduler.
     */

.Lpi5_post_el2:
    dsb     sy
    isb

#endif

#if defined(PLATFORM_JETSON_ORIN_NANO)
    /*
     * EL2 UART PROBE: Test peripheral access from EL2.
     *
     * Previous tests (on the removed kexec entry, #1252) confirmed:
     *   - SLM-OS enters at EL2 (via PSCI SYSTEM_OFF probe)
     *   - UARTA (0x03100000) write from EL2 triggers CBB error
     *
     * This test tries UARTC (0x0C280000) — the peripheral a forum user
     * successfully accessed from EL2 on Jetson Orin. Different UARTs
     * may be in different CBB firewall domains.
     *
     * Also tests UARTD (0x031D0000) as a third option.
     *
     * NS16550 THR at offset 0, reg-shift=2 (4-byte spacing).
     * UART clocks: UARTA's clock state after UEFI is not known.
     *              UARTC clock status unknown (may need BPMP enablement).
     *
     * If any write succeeds, characters appear on whatever serial adapter
     * is monitoring that UART. If CBB blocks, EL3 logs the RAS error.
     */

    /*
     * Enable VHE (Virtual Host Extensions) at EL2.
     *
     * With VHE, the CPU transparently redirects EL1 register names to EL2:
     *   SCTLR_EL1 → SCTLR_EL2,  VBAR_EL1 → VBAR_EL2
     *   TTBR0_EL1 → TTBR0_EL2,  TTBR1_EL1 → TTBR1_EL2
     *   TCR_EL1 → TCR_EL2,      MAIR_EL1 → MAIR_EL2
     *   CPACR_EL1 → CPTR_EL2    (with CPACR-compatible format)
     *
     * This means the entire existing kernel code works unmodified at EL2.
     * Exceptions are taken to EL2 (TGE=1), not EL1.
     *
     * HCR_EL2 bits:
     *   E2H (bit 34): Enable EL1→EL2 register redirection
     *   TGE (bit 27): Trap General Exceptions to EL2
     *   RW  (bit 31): EL1 is AArch64
     *
     * Gated on `CurrentEL == EL2`. UEFI-direct boot on Jetson enters at
     * EL2+VHE (contrary to PR #226's EL1 conclusion — that was misled by
     * an ArmCpuDxe PC-reporting quirk and DAIF.D masking brk probes; see
     * docs/archive/investigations/jetson-uefi-direct-result.md §§5/5a/5b)
     * and takes the fall-through branch here.
     *
     * CurrentEL[3:2] encodes the EL: 0b00=EL0, 0b01=EL1, 0b10=EL2,
     * 0b11=EL3. Value 0b1000 = 8 means EL2.
     *
     * HCR_EL2 sequence (Path-2 P3 fix, 2026-04-17):
     * Read-modify-write instead of unconditional overwrite.
     *
     *   Why not overwrite: UEFI at this point has TGE|RW set and
     *   potentially other bits (HCD, TRVM, firmware-specific
     *   virtualization traps). Clobbering those mid-flight while
     *   UEFI's MMU is still configured for the prior regime is
     *   what hung PR #219 / #226 / #239's UEFI-direct probes
     *   (docs/archive/investigations/jetson-uefi-direct-result.md §5c).
     *
     *   Why this is safe here: the EFI path above (.Lefi_continue)
     *   has already turned the active EL2 MMU off, E2H-aware (with
     *   E2H=0 it writes SCTLR_EL2; writing the dormant SCTLR_EL1
     *   would leave the real EL2 MMU running). With MMU off, flipping
     *   HCR_EL2.E2H 0→1 no longer tears down an active translation
     *   regime.
     *
     *   What the ORR targets: OR in (E2H|RW|TGE) to guarantee VHE
     *   is on, EL1 is AArch64, and general exceptions route to
     *   EL2. Pre-existing bits (API, APK, AMO, IMO, FMO, HCD, VM,
     *   firmware-specific) are preserved.
     */
    mrs     x10, CurrentEL
    cmp     x10, #8
    b.ne    .Ljetson_post_setup            /* not EL2 → skip EL2 code */

    mrs     x10, hcr_el2
    ldr     x11, =((1 << 34) | (1 << 31) | (1 << 27))
    orr     x10, x10, x11
    msr     hcr_el2, x10
    isb

    /*
     * Disable the ARM generic timers so no compare value left by the
     * firmware that ran before can fire before SLM-OS installs its
     * vectors. (Added for stale Linux timer IRQs on the removed kexec
     * entry, which cascaded through the GIC into CBB/RAS errors, #1252.)
     * Disable all timer controls early.
     *
     * With VHE (E2H=1), CNTP_CTL_EL0 and CNTV_CTL_EL0 control the
     * host physical and virtual timers respectively.
     */
    msr     cntp_ctl_el0, xzr      /* Disable physical timer */
    msr     cntv_ctl_el0, xzr      /* Disable virtual timer */
    msr     cnthp_ctl_el2, xzr     /* Disable hypervisor physical timer */
    isb

    /* Quick UARTC confirmation — write "EL2\r\n" to verify serial works */
    ldr     x11, =0x0C280000       /* UARTC base (accessible from EL2) */
    mov     w12, #'E'
    str     w12, [x11]
    mov     w12, #'L'
    str     w12, [x11]
    mov     w12, #'2'
    str     w12, [x11]
    mov     w12, #'\r'
    str     w12, [x11]
    mov     w12, #'\n'
    str     w12, [x11]

.Ljetson_post_setup:
    /*
     * Boot invariant: SCTLR.SPAN=1 and PSTATE.PAN=0, set here rather than
     * taken from whatever ran on this CPU before. Kernel code reads user
     * pointers directly (no copy_from_user, #29), so PAN must be SLM-OS's
     * own decision. SPAN=0 re-arms PAN on every exception taken to this
     * EL, and then each syscall that dereferences a user pointer takes a
     * level-3 permission fault. UEFI-direct already enters with SPAN=1,
     * PAN=0, so on the supported path this changes nothing; it guards
     * against an entry state that differs.
     *
     * History (#1079): the removed Linux kexec entry (#1252) reached here
     * with SPAN=0 and PAN=1 on the boot CPU (SCTLR 0x30401805), and every
     * syscall faulted on CPU 0.
     *
     * Both are needed: setting SPAN leaves the current PSTATE.PAN
     * alone. SCTLR_EL1 is SCTLR_EL2 here on the E2H=1 path.
     */
    mrs     x10, sctlr_el1
    orr     x10, x10, #(1 << 23)           /* SPAN: leave PAN alone on entry */
    msr     sctlr_el1, x10
    msr     pan, xzr                       /* PSTATE.PAN = 0 */
    isb
#endif

    /*
     * Save DTB address (x0) to callee-saved register.
     * x0 holds the DTB pointer when the loader passes one (the Pi 5
     * firmware; on a UEFI-direct boot, the EFI stub's return value, the
     * firmware's FDT configuration table or NULL). QEMU enters an ELF
     * loaded with -kernel with x0 = 0; kernel_main then finds QEMU's
     * blob in memory (dtb_qemu_find_boot_blob, #1788). Preserved for
     * kernel_main either way.
     */
    mov     x19, x0

    /*
     * Boot-CPU check. Jetson skips it (see below); Pi 5 and QEMU send
     * any CPU other than MPIDR 0 to secondary_spin.
     */
#if defined(PLATFORM_RASPI5)
    /* Pi 5 BCM2712: CPU ID is in MPIDR Aff1 (bits 15:8), not Aff0.
     * MPIDR values: CPU0=0x000, CPU1=0x100, CPU2=0x200, CPU3=0x300 */
    mrs     x1, mpidr_el1
    lsr     x1, x1, #8
    and     x1, x1, #0xFF
    cbz     x1, primary_cpu
    b       secondary_spin
#elif defined(PLATFORM_QEMU_VIRT)
    /* QEMU virt: CPU ID is in MPIDR Aff0 (bits 7:0) */
    mrs     x1, mpidr_el1
    and     x1, x1, #0xFF
    cbz     x1, primary_cpu
    b       secondary_spin
#endif
    /* Jetson: no MPIDR check. kernel_main's "unsupported entry" refusal
     * (#1252) must be printed by whichever CPU a non-UEFI loader entered
     * on; sending a non-zero MPIDR to secondary_spin would hang it with
     * no refusal line. SMP bring-up resolves every CPU through
     * cpu_logical_map[], built from the CPU that entered, so nothing
     * needs that CPU to be MPIDR 0. */

primary_cpu:
    /*
     * Mask ALL exceptions before any stack/BSS/FPU setup.
     *
     * Interrupts left pending by whatever ran before (on Jetson's removed
     * kexec entry, stale Linux timers and peripherals, #1252) must not be
     * taken: without a valid VBAR, any exception causes an
     * unpredictable crash. This MUST be the first instruction after the
     * primary_cpu: label, before stack/FPU/BSS setup.
     *
     * Note: on non-Pi5 platforms, some code at real_start runs before we
     * reach primary_cpu (EFI detection, UART debug). That code does not
     * allocate a stack or touch BSS, so a spurious exception would only
     * corrupt scratch GPRs — survivable. After this instruction, DAIF
     * stays masked through vmm_init (mmu_enable restores it rather than
     * clearing it); kernel_main unmasks D and A after vmm_init and I
     * and F after gic_init and timer_init (#1198).
     *
     * DAIF bits: D=Debug, A=SError, I=IRQ, F=FIQ
     */
    msr     daifset, #0xF

    /*
     * Set up the stack pointer.
     * Stack grows downward, so point to top of stack area.
     *
     * UEFI loads us at an arbitrary address. We must calculate addresses
     * relative to our actual load address, not the linker's assumed base.
     * Use adr to get the actual address of _start, then add known offsets.
     */
    adr     x0, _start                      /* x0 = actual runtime address of _start */
    ldr     x1, .Lstack_offset              /* x1 = offset from _start to __stack_top */
    add     x1, x0, x1                      /* x1 = actual __stack_top address */
    mov     sp, x1

    /*
     * Enable FPU and SIMD (NEON).
     * CPACR_EL1 bits [21:20] control access to SIMD/FP:
     *   00 = trap all access
     *   01 = trap EL0 access only
     *   10 = trap all access
     *   11 = no trapping
     * We set bits [21:20] = 11 to enable full access.
     */
    mov     x1, #(3 << 20)
    msr     cpacr_el1, x1
    isb

    /*
     * Clear the BSS section.
     * BSS contains uninitialized global/static variables.
     * Calculate addresses relative to actual _start location.
     *
     * These stores (and every other one before vmm_init turns the
     * caches on) go to DRAM with SCTLR.C=0. mmu_enable invalidates
     * the whole image by VA before setting SCTLR.C, so no stale line
     * for the BSS or the boot stack is read afterwards (#1197).
     */
    adr     x0, _start                      /* x0 = actual runtime address of _start */
    ldr     x1, .Lbss_start_offset          /* x1 = offset to __bss_start */
    ldr     x2, .Lbss_end_offset            /* x2 = offset to __bss_end */
    add     x1, x0, x1                      /* x1 = actual __bss_start */
    add     x2, x0, x2                      /* x2 = actual __bss_end */
    /* The UEFI stub zeroed the BSS with the caches on (#25,
     * SLMOS_PRERELOCATED_DONE): skip the caches-off clear, which takes
     * seconds for a BSS this size. Every other path, including the
     * stub's fallback, reads SLMOS_PRERELOCATED_NO and clears here. */
    adrp    x3, slmos_efi_prerelocated
    ldr     w3, [x3, :lo12:slmos_efi_prerelocated]
    cmp     w3, #SLMOS_PRERELOCATED_DONE
    b.eq    bss_done
bss_clear:
    cmp     x1, x2
    b.ge    bss_done
    str     xzr, [x1], #8
    b       bss_clear
bss_done:

    /*
     * Set up exception vector table.
     * VBAR_EL1 holds the base address of the vector table.
     * Calculate address relative to actual _start location.
     */
    adr     x0, _start                          /* x0 = actual runtime address of _start */
    ldr     x1, .Lvectors_offset                /* x1 = offset to exception_vectors */
    add     x1, x0, x1                          /* x1 = actual exception_vectors address */
    msr     vbar_el1, x1
    isb

#ifdef JETSON_EL1_SMOKE
    /*
     * Jetson EL1 smoke test (one-shot). Never returns. Drops to EL1,
     * reads PCIe APPL + XHCI MMIO, prints via UARTC, halts. Used to
     * determine whether CBB firewall gates by EL or by kernel
     * signature — see kernel/tests/jetson_el1_smoke.S.
     */
    bl      jetson_el1_smoke
    b       halt            /* unreachable — smoke test halts itself;
                             * kept as belt-and-braces if that changes. */
#endif

    /*
     * Jump to C code.
     * Pass DTB address as first argument (x0).
     * kernel_main() should not return, but if it does,
     * we fall through to the halt loop.
     */
    mov     x0, x19             /* DTB address from saved register */
    bl      kernel_main

    /* Fall through to halt if kernel_main returns */

halt:
    /*
     * Halt the CPU.
     * WFI = Wait For Interrupt, puts CPU in low-power state.
     */
    wfi
    b       halt

secondary_spin:
    /*
     * Secondary CPUs wait here.
     * In Phase 2, we'll implement proper multi-core bring-up.
     */
    wfe                         /* Wait For Event */
    b       secondary_spin

/*
 * Literal pool for position-independent addressing.
 * These offsets are calculated by the linker and used to compute
 * actual runtime addresses when UEFI loads us at an arbitrary location.
 */
    .align  3
.Lstack_offset:
    .quad   __stack_top - _start
.Lbss_start_offset:
    .quad   __bss_start - _start
.Lbss_end_offset:
    .quad   __bss_end - _start
.Lvectors_offset:
    .quad   exception_vectors - _start

/*
 * Note: Exception vector table is now in vectors.S
 */

#if defined(PLATFORM_JETSON_ORIN_NANO)
/*
 * =========================================================================
 * Early EL2 exception vector table — UEFI-direct diagnostic
 * =========================================================================
 *
 * Installed by efi_stub_entry() immediately after a successful
 * ExitBootServices so any synchronous fault during the UEFI→SLM-OS
 * transition (the post-EBS MMU-off and relocation, the return to
 * boot.S, the Jetson EL2 block's HCR_EL2 write, UARTC probe,
 * timer disables) lands in this handler instead of bouncing to
 * UEFI's VBAR_EL2 — which on post-EBS firmware points into
 * ArmCpuDxe memory that may have been freed or may depend on Boot
 * Services state that no longer exists. A fault into that handler
 * is the current silent-hang failure mode on the UEFI-direct path
 * (docs/archive/investigations/jetson-uefi-direct-result.md §5c).
 *
 * At fault time the handler:
 *   1. Disables EL2 MMU so subsequent MMIO/DRAM accesses don't
 *      recurse through the (potentially broken) translation that
 *      faulted in the first place.
 *   2. Records ESR_EL2, ELR_EL2, FAR_EL2, SPSR_EL2, HCR_EL2,
 *      CurrentEL and a magic signature to `jetson_early_fault_slot`
 *      (BSS, PC-reachable via adrp+add) so a future debugger /
 *      warm-reset recovery path can identify what happened.
 *   3. Emits "!FAULT\r\n" over UARTC (0x0C280000) as a real-time
 *      signal that the handler fired. One attempt per register;
 *      if UARTC MMIO itself faults, SError stays masked by the
 *      automatic PSTATE.DAIF set on exception entry so the async
 *      abort doesn't recurse.
 *   4. WFE-loops forever.
 *
 * Design notes:
 *   - Uses only x10-x12. No stack required — safe even if SP is
 *     corrupted or unmapped.
 *   - VBAR_EL2 requires 0x800 (2KB) alignment; each of the 16
 *     vectors is 0x80 (128) bytes. Total table size: 2048 bytes.
 *   - All 16 vectors funnel to the same handler — we don't care
 *     which class of exception fired, only that one did.
 *   - The scratch slot is in BSS so UEFI's VirtualSize zero-fill
 *     guarantees it starts at zero; the magic signature lets a
 *     reader distinguish "handler fired" from "slot untouched".
 *   - No explicit cache maintenance on the slot writes: the
 *     handler disables EL2 MMU + caches (SCTLR_EL2.M/C/I clear)
 *     BEFORE storing, so writes go through Device-nGnRnE and land
 *     in DRAM directly. A follow-up reader (a warm-reset dump)
 *     sees them without dc civac. If the
 *     MMU-disable step is ever moved AFTER the slot writes, add
 *     `dc civac` + `dsb sy` per store.
 */
.balign 0x800
.global jetson_early_vbar_el2
jetson_early_vbar_el2:
    /* Current EL with SP0 (EL2t) */
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    /* Current EL with SPx (EL2h) — normal case */
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    /* Lower EL using AArch64 */
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    /* Lower EL using AArch32 — not supported */
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault
    .balign 0x80
    b       .Ljetson_early_fault

    .balign 0x80
.Ljetson_early_fault:
    /* Disable EL2 MMU + caches so subsequent accesses bypass
     * translation. Clearing M prevents nested translation faults
     * from the handler's own MMIO/DRAM accesses. Clearing I+C
     * avoids pulling stale cache state. */
    mrs     x10, sctlr_el2
    bic     x10, x10, #(1 << 0)           /* M  */
    bic     x10, x10, #(1 << 2)           /* C  */
    bic     x10, x10, #(1 << 12)          /* I  */
    msr     sctlr_el2, x10
    dsb     sy
    isb

    /* Scratch slot base: adrp+add gives a full 32-bit PC-relative
     * address, reaching BSS regardless of .data/.text distance. */
    adrp    x10, jetson_early_fault_slot
    add     x10, x10, :lo12:jetson_early_fault_slot

    /* Magic "__EL2FAT" — stored so a hexdump / strings(1) on the
     * slot produces the readable string "__EL2FAT" starting at
     * offset 0. Memory layout: addr+0..7 = {'_','_','E','L','2',
     * 'F','A','T'}. For a little-endian STR of a uint64, each
     * halfword in x11 becomes two bytes at addr+(N/8) and
     * addr+(N/8)+1, where N is the low bit of the halfword. The
     * low byte of each halfword lands at the lower address. */
    movz    x11, #0x5F5F                  /* addr+0..1: "__" */
    movk    x11, #0x4C45, lsl #16         /* addr+2..3: "EL" */
    movk    x11, #0x4632, lsl #32         /* addr+4..5: "2F" */
    movk    x11, #0x5441, lsl #48         /* addr+6..7: "AT" */
    str     x11, [x10, #0x00]

    mrs     x11, esr_el2
    str     x11, [x10, #0x08]
    mrs     x11, elr_el2
    str     x11, [x10, #0x10]
    mrs     x11, far_el2
    str     x11, [x10, #0x18]
    mrs     x11, spsr_el2
    str     x11, [x10, #0x20]
    mrs     x11, hcr_el2
    str     x11, [x10, #0x28]
    mrs     x11, CurrentEL
    str     x11, [x10, #0x30]
    dsb     sy

    /* No explicit daifset here: on EL2 exception entry, ARMv8
     * hardware sets PSTATE.DAIF (D, A, I, F all masked). SError is
     * already held, so if the UARTC writes below raise an async
     * abort (CBB firewall, translation), it stays pending for the
     * duration of the WFE loop rather than recursing through this
     * handler. */

    /* Emit "!FAULT\r\n" over UARTC followed by a dump of the key
     * EL2 exception registers. Without the dump, the reporter sees
     * only that a fault occurred — with it, we get ESR_EL2 (EC and
     * ISS, the single most useful value), ELR_EL2 (the faulting
     * PC), FAR_EL2 (the faulting VA), HCR_EL2 (to cross-check P3's
     * changes held), and SPSR_EL2 (PSTATE at fault time). Scratch
     * slot x10 still points at `jetson_early_fault_slot`; values
     * are at offsets 0x08/0x10/0x18/0x28/0x20 respectively.
     *
     * Every character goes through `.Ljetson_early_putc` which
     * polls UARTC LSR.THRE (bit 5 at offset 0x14) before writing.
     * An earlier revision of this handler streamed bytes directly
     * to the THR register and silently dropped everything past
     * the first ~36 bytes (the NS16550 TX FIFO filled faster than
     * the TCU/USB-C redirector could drain it; field-observed by
     * the P3 hardware probe that got truncated at "ELR=0x02B000"
     * despite the handler looping through all 16 hex digits).
     * w14 holds the character to emit throughout; x11 is the
     * UARTC base. BL clobbers x30 but the top-level handler never
     * `ret`s (ends in WFE), so that's fine here; `.Ljetson_early_
     * emit_hex64` saves/restores x30 around its own loop. */
    ldr     x11, =0x0C280000
    mov     w14, #'!';  bl .Ljetson_early_putc
    mov     w14, #'F';  bl .Ljetson_early_putc
    mov     w14, #'A';  bl .Ljetson_early_putc
    mov     w14, #'U';  bl .Ljetson_early_putc
    mov     w14, #'L';  bl .Ljetson_early_putc
    mov     w14, #'T';  bl .Ljetson_early_putc
    mov     w14, #'\r'; bl .Ljetson_early_putc
    mov     w14, #'\n'; bl .Ljetson_early_putc

    /* ESR=0xVVVVVVVVVVVVVVVV\r\n */
    mov     w14, #'E';  bl .Ljetson_early_putc
    mov     w14, #'S';  bl .Ljetson_early_putc
    mov     w14, #'R';  bl .Ljetson_early_putc
    mov     w14, #'=';  bl .Ljetson_early_putc
    mov     w14, #'0';  bl .Ljetson_early_putc
    mov     w14, #'x';  bl .Ljetson_early_putc
    ldr     x12, [x10, #0x08]
    bl      .Ljetson_early_emit_hex64
    mov     w14, #'\r'; bl .Ljetson_early_putc
    mov     w14, #'\n'; bl .Ljetson_early_putc

    /* ELR=0xVVVVVVVVVVVVVVVV\r\n (the faulting PC — raw MRS
     * value; ArmCpuDxe's -0x10000 display quirk does NOT apply
     * here, this is ELR_EL2 as our handler read it). */
    mov     w14, #'E';  bl .Ljetson_early_putc
    mov     w14, #'L';  bl .Ljetson_early_putc
    mov     w14, #'R';  bl .Ljetson_early_putc
    mov     w14, #'=';  bl .Ljetson_early_putc
    mov     w14, #'0';  bl .Ljetson_early_putc
    mov     w14, #'x';  bl .Ljetson_early_putc
    ldr     x12, [x10, #0x10]
    bl      .Ljetson_early_emit_hex64
    mov     w14, #'\r'; bl .Ljetson_early_putc
    mov     w14, #'\n'; bl .Ljetson_early_putc

    /* FAR=0xVVVVVVVVVVVVVVVV\r\n */
    mov     w14, #'F';  bl .Ljetson_early_putc
    mov     w14, #'A';  bl .Ljetson_early_putc
    mov     w14, #'R';  bl .Ljetson_early_putc
    mov     w14, #'=';  bl .Ljetson_early_putc
    mov     w14, #'0';  bl .Ljetson_early_putc
    mov     w14, #'x';  bl .Ljetson_early_putc
    ldr     x12, [x10, #0x18]
    bl      .Ljetson_early_emit_hex64
    mov     w14, #'\r'; bl .Ljetson_early_putc
    mov     w14, #'\n'; bl .Ljetson_early_putc

    /* HCR=0xVVVVVVVVVVVVVVVV\r\n */
    mov     w14, #'H';  bl .Ljetson_early_putc
    mov     w14, #'C';  bl .Ljetson_early_putc
    mov     w14, #'R';  bl .Ljetson_early_putc
    mov     w14, #'=';  bl .Ljetson_early_putc
    mov     w14, #'0';  bl .Ljetson_early_putc
    mov     w14, #'x';  bl .Ljetson_early_putc
    ldr     x12, [x10, #0x28]
    bl      .Ljetson_early_emit_hex64
    mov     w14, #'\r'; bl .Ljetson_early_putc
    mov     w14, #'\n'; bl .Ljetson_early_putc

    /* SPR=0xVVVVVVVVVVVVVVVV\r\n (SPSR_EL2) */
    mov     w14, #'S';  bl .Ljetson_early_putc
    mov     w14, #'P';  bl .Ljetson_early_putc
    mov     w14, #'R';  bl .Ljetson_early_putc
    mov     w14, #'=';  bl .Ljetson_early_putc
    mov     w14, #'0';  bl .Ljetson_early_putc
    mov     w14, #'x';  bl .Ljetson_early_putc
    ldr     x12, [x10, #0x20]
    bl      .Ljetson_early_emit_hex64
    mov     w14, #'\r'; bl .Ljetson_early_putc
    mov     w14, #'\n'; bl .Ljetson_early_putc

    dsb     sy

.Ljetson_early_fault_hang:
    wfe
    b       .Ljetson_early_fault_hang

/*
 * Wait for UARTC TX FIFO to drain, then write one byte.
 *
 * Inputs:
 *   x11 = UARTC base (0x0C280000)
 *   w14 = byte to write
 * Clobbers: x15
 * Preserves: x30 (this routine does not use bl internally)
 *
 * Every LSR read is preceded by `dsb sy` — documented in
 * kernel/drivers/uart_tegra.c as required on Tegra: without it,
 * speculative / out-of-order reads return stale LSR data
 * (THRE=0 even when the FIFO has drained) and the loop spins
 * indefinitely. This is the same failure mode that made the
 * first P3-with-hex-dump probe emit only marker C and nothing
 * afterwards (the LSR-wait loop never exited).
 */
.Ljetson_early_putc:
.Ljetson_early_putc_wait:
    dsb     sy
    ldr     w15, [x11, #0x14]              /* LSR (offset 5, shift-2) */
    tst     w15, #0x20                     /* THRE = bit 5 */
    b.eq    .Ljetson_early_putc_wait
    str     w14, [x11]                     /* THR */
    ret

/*
 * Emit x12 as 16 hex digits (MSB first) over UARTC.
 *
 * Inputs:
 *   x11 = UARTC base (0x0C280000)
 *   x12 = value to emit
 * Clobbers: x13, x14, x15, x16
 * Preserves: x30 via save/restore through x16
 * Stack:     none required.
 *
 * Uses `.Ljetson_early_putc` for each digit, which preserves x30
 * itself but WE call it with bl, which clobbers OUR x30 — hence
 * the save/restore pattern via x16 (scratch-safe, AAPCS IP0).
 */
.Ljetson_early_emit_hex64:
    mov     x16, x30                       /* save caller's LR */
    mov     x13, #60                       /* bit shift: 60, 56, ..., 0 */
.Ljetson_early_emit_hex64_loop:
    lsr     x14, x12, x13
    and     x14, x14, #0xf
    cmp     x14, #10
    b.lt    .Ljetson_early_emit_hex64_add_zero
    add     x14, x14, #('A' - '0' - 10)
.Ljetson_early_emit_hex64_add_zero:
    add     x14, x14, #'0'
    bl      .Ljetson_early_putc
    subs    x13, x13, #4
    b.ge    .Ljetson_early_emit_hex64_loop
    mov     x30, x16                       /* restore caller's LR */
    ret

.section .bss
.balign 64
.global jetson_early_fault_slot
jetson_early_fault_slot:
    .skip 64                              /* 8 × uint64_t */
.global jetson_early_fault_slot_end
jetson_early_fault_slot_end:

/* Restore the original section the file opened in (`.text.boot`)
 * so any code added below this block lands in the boot text
 * section rather than plain `.text`. Without this, a future edit
 * that appends routines after `#endif` would silently land in the
 * wrong section and potentially outside the kernel's first
 * segment. */
.section .text.boot
#endif /* PLATFORM_JETSON_ORIN_NANO */

