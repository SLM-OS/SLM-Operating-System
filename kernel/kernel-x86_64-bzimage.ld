/*
 * kernel-x86_64-bzimage.ld — linker script for the Linux bzImage build.
 *
 * Same memory layout as kernel-x86_64-kexec.ld (load at 0x20000000 —
 * clear of the running Ubuntu kernel at kexec time) but places a
 * new section `.bzimage_entry` at a fixed 0x200 offset from the load
 * base. kexec-tools' bzImage64 loader jumps to `load_addr + 0x200`
 * after copying the payload, so the bzImage entry stub MUST sit
 * exactly there — an alignment or a stray extra byte in .multiboot
 * would desynchronise it.
 *
 * Selected when CMake is configured with BZIMAGE_BUILD=1 (and, by
 * implication, KEXEC_BUILD=1 or compatible load address). Neither the
 * bare-metal UEFI path (kernel-x86_64.ld) nor the Multiboot2 kexec
 * path (kernel-x86_64-kexec.ld) is affected.
 */

OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start_bzimage)

/* Same as kexec: load high to clear running-Linux memory. */
KERNEL_PHYS = 0x20000000;

SECTIONS
{
    . = KERNEL_PHYS;

    /* Multiboot header — unused by kexec (it reads the bzImage
     * setup_header instead), but harmless to leave so the same
     * image also boots via GRUB if ever needed. Small: ~40 bytes. */
    .multiboot : ALIGN(8)
    {
        KEEP(*(.multiboot))
    }
    __multiboot_end = .;

    /* Force the bzImage entry stub to exactly KERNEL_PHYS + 0x200.
     * The top-level ASSERT below checks that .multiboot didn't
     * overrun this offset. */
    . = KERNEL_PHYS + 0x200;
    .bzimage_entry :
    {
        KEEP(*(.bzimage_entry))
    }

    /* Rest of the kernel — same structure as the other X86_64
     * linker scripts. .text gets aligned to a 4 KiB boundary, which
     * puts trampoline32's _start at KERNEL_PHYS + 0x1000 just like
     * the kexec / bare-metal builds. */
    .text : ALIGN(4096)
    {
        __text_start = .;
        *(.text.boot)
        *(.text .text.*)
        __text_end = .;
    }

    .rodata : ALIGN(4096)
    {
        __rodata_start = .;
        *(.rodata .rodata.*)
        __rodata_end = .;
    }

    .data : ALIGN(4096)
    {
        __data_start = .;
        *(.data .data.*)
        __data_end = .;
    }

    .bss : ALIGN(4096)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        __bss_end = .;
    }

    .page_tables (NOLOAD) : ALIGN(4096)
    {
        *(.page_tables)
    }

    . = ALIGN(4096);
    __kernel_end = .;

    __kernel_size       = __kernel_end - KERNEL_PHYS;
    __kernel_code_size  = __rodata_start - __text_start;
    __kernel_file_size  = __bss_start - KERNEL_PHYS;

    /DISCARD/ :
    {
        *(.comment)
        *(.eh_frame)
        *(.note*)
    }
}

/* Hard constraint: the Multiboot headers must fit entirely inside
 * the first 0x200 bytes of the image, because kexec-tools'
 * bzImage64 loader jumps to exactly KERNEL_PHYS + 0x200 and any
 * overrun would push .bzimage_entry past that address silently.
 * Fail at link time instead of silently producing a broken bzImage. */
ASSERT(__multiboot_end <= KERNEL_PHYS + 0x200,
    "error: .multiboot section overran 0x200 bytes — bzImage entry stub misplaced")

/* `gdt64` is referenced as `.long gdt64` in trampoline32.S; pin
 * sub-4GB so a future link-address change fails loud here rather
 * than silently truncating the GDT pointer. `gdt64` is local;
 * assert on its sibling `gdt64_ptr` in the same `.rodata.gdt`
 * section (exported via `.global`). */
ASSERT(gdt64_ptr < 0x100000000,
    "gdt64 must fit in trampoline32.S's .long gdt64 (sub-4GB)")

/* #1693: vmm_x86.c changes the page permissions at these addresses. */
ASSERT(__rodata_start % 4096 == 0 && __data_start % 4096 == 0,
    "Constants and data must start on a page of their own (#1693)")
