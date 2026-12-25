/*
 * kernel-raspi5.ld - Linker script for SLM-OS on Raspberry Pi 5
 *
 * Memory layout for Raspberry Pi 5 (BCM2712):
 *   RAM starts at 0x00000000
 *   Kernel is loaded at 0x80000 by firmware (64-bit mode)
 *
 * Segment layout:
 *   .text segment (RX) - code and read-only data
 *   .data segment (RW) - initialized and uninitialized data
 */

ENTRY(_start)

/*
 * Program headers define ELF segments with proper permissions.
 * This eliminates the RWX warning by separating code from data.
 */
PHDRS
{
    text PT_LOAD FLAGS(5);   /* PF_R | PF_X = 0x5 (read + execute) */
    data PT_LOAD FLAGS(6);   /* PF_R | PF_W = 0x6 (read + write) */
}

MEMORY
{
    /*
     * Raspberry Pi 5 4GB model
     * Kernel loaded at 0x80000 by firmware
     * Reserve first 512KB for firmware/bootloader use
     */
    RAM (rwx) : ORIGIN = 0x80000, LENGTH = 1024M - 512K
}

SECTIONS
{
    /* ================================================================
     * TEXT SEGMENT (RX) - Code and read-only data
     * ================================================================ */

    /* Code section - starts at load address (0x80000).
     * EXCLUDE_FILE pulls user_smoke.c.obj (and user_bench.c.obj,
     * USER_BENCH=ON) out of the main .text/.rodata
     * so the .text.user output below gets it instead. */
    .text : {
        __text_start = .;
        KEEP(*(.text.boot))     /* Boot code first */
        *(EXCLUDE_FILE(*user_smoke.c.obj *user_bench.c.obj) .text)
        *(EXCLUDE_FILE(*user_smoke.c.obj *user_bench.c.obj) .text.*)
        __text_end = .;
    } > RAM :text

    /* Read-only data - same segment as code, own pages: the kernel maps it
     * not executable (vmm.c, #1693) */
    .rodata ALIGN(4096) : {
        __rodata_start = .;
        *(EXCLUDE_FILE(*user_smoke.c.obj *user_bench.c.obj) .rodata)
        *(EXCLUDE_FILE(*user_smoke.c.obj *user_bench.c.obj) .rodata.*)
        __rodata_end = .;
    } > RAM :text

    /* User-mode smoke section (#697 PR-4) — page-aligned + page-padded
     * so the per-task L1 can map exactly this range with VMM_FLAG_USER
     * without leaking adjacent kernel text/rodata. */
    .text.user ALIGN(4096) : {
        __text_user_start = .;
        *(.text.user .text.user.*)
        *(.rodata.user .rodata.user.*)
        . = ALIGN(4096);
        __text_user_end = .;
    } > RAM :text
    ASSERT(__text_user_end - __text_user_start <= 4096,
           ".text.user is over one page: it would overlap the EL0 stack (USER_STACK_PAGE_VA)")

    /* ================================================================
     * DATA SEGMENT (RW) - Initialized and uninitialized data
     * ================================================================ */

    /* Page-align segment boundary */
    . = ALIGN(4096);

    /* Initialized data */
    .data ALIGN(4096) : {
        __data_start = .;
        *(.data .data.*)
        __data_end = .;
    } > RAM :data

    /* Uninitialized data (BSS) */
    .bss : {
        . = ALIGN(16);
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
    } > RAM :data

    /*
     * Stack - 16 KB, placed after BSS
     */
    .stack (NOLOAD) : {
        . = ALIGN(16);
        __stack_bottom = .;
        . = . + 0x4000;         /* 16 KB stack */
        __stack_top = .;
    } > RAM :data

    /* End of kernel image */
    . = ALIGN(4096);            /* Page-align end for clean memory layout */
    __kernel_end = .;

    /* Kernel size calculations */
    _kernel_size = __kernel_end - _start;
    _kernel_file_size = __data_end - _start;

    /* Code section size in file (for PE header compatibility with boot.S) */
    _kernel_code_size = __data_end - _start - 0x10000;

    /* Discard unwanted sections */
    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}

/* Sanity check: kernel must fit below the stack region (0x04000000).
 * Bumped from the original 0x01080000 (16 MB) on 2026-04-21 to
 * accommodate large embedded HEFs under USER_HEF_BLOB (Phase 8) —
 * ResNet-18 Hailo-8L is ~18 MB alone. Pi 5 has 8 GB RAM and the
 * kernel base is 0x80000, so 0x04000000 (64 MB) gives plenty of
 * headroom without colliding with anything else. Update in lockstep
 * if the stack base in boot.S moves. */
ASSERT(__kernel_end < 0x04000000, "Kernel image too large!")

/* #1197: mmu_enable invalidates [_start, __kernel_end) by VA before the
 * primary turns its caches on (vmm_boot_caches_off_range). The BSS
 * clear and the boot stack are written with caches off, so both must
 * lie inside that range. */
ASSERT(__bss_start >= _start && __bss_end <= __kernel_end,
       "BSS outside the caches-off invalidate range (#1197)")
ASSERT(__stack_bottom >= _start && __stack_top <= __kernel_end,
       "Boot stack outside the caches-off invalidate range (#1197)")

/* #1693: vmm.c changes the page permissions at these addresses. */
ASSERT(__rodata_start % 4096 == 0 && __data_start % 4096 == 0,
       "Constants and data must start on a page of their own (#1693)")
