/*
 * trampoline32.S - Pure 32-bit Multiboot2 entry point
 *
 * This is compiled as 32-bit and handles the transition to 64-bit long mode.
 * It then jumps to entry64 (defined elsewhere) which is in 64-bit code.
 *
 * Compile with: gcc -m32 -c trampoline32.S -o trampoline32.o
 */

#include "com1_uart_init.inc"

.set MULTIBOOT2_MAGIC,     0xE85250D6
.set MULTIBOOT2_ARCH,      0
.set MULTIBOOT2_HEADER_LENGTH, multiboot_header_end - multiboot_header
.set MULTIBOOT2_CHECKSUM,  -(MULTIBOOT2_MAGIC + MULTIBOOT2_ARCH + MULTIBOOT2_HEADER_LENGTH)
.set MULTIBOOT2_BOOTLOADER_MAGIC, 0x36D76289

/* Multiboot v1 (the older format) — added for kexec-tools which has
 * had stable multiboot-x86 loader support much longer than
 * multiboot2-x86. GRUB still prefers multiboot2 (both are present). */
.set MULTIBOOT1_MAGIC,     0x1BADB002
.set MULTIBOOT1_FLAGS,     0              /* no address or video requests */
.set MULTIBOOT1_CHECKSUM,  -(MULTIBOOT1_MAGIC + MULTIBOOT1_FLAGS)

/* Page tables and stack - defined in entry64.S */
.extern boot_pml4
.extern boot_pdpt
.extern boot_pd
.extern stack_top

/* 64-bit entry point - defined in entry64.S */
.extern entry64

/*
 * Multiboot2 Header
 *
 * No framebuffer tag — GRUB EFI cannot always set a video mode.
 * The kernel uses COM1 serial for console output.
 *
 * Explicit MULTIBOOT_HEADER_TAG_ENTRY_ADDRESS (type=3) points kexec
 * at _start. Without it, kexec-tools' multiboot2-x86 loader falls
 * back to ELF e_entry — which is the same value — but some code
 * paths (purgatory, older kexec-tools builds) reportedly ignore
 * e_entry without the tag. Belt-and-suspenders: include both.
 */
.section .multiboot, "a"
.align 8
/* Multiboot v1 header comes first so kexec's multiboot-x86 loader
 * finds it in the early scan (spec requires magic within first 8
 * KiB). GRUB and kexec --type=multiboot2-x86 continue to find the
 * multiboot2 magic immediately after. */
multiboot1_header:
    .long MULTIBOOT1_MAGIC
    .long MULTIBOOT1_FLAGS
    .long MULTIBOOT1_CHECKSUM

.align 8
multiboot_header:
    .long MULTIBOOT2_MAGIC
    .long MULTIBOOT2_ARCH
    .long MULTIBOOT2_HEADER_LENGTH
    .long MULTIBOOT2_CHECKSUM

    /* Entry address tag: type=3, flags=0, size=12, entry_addr=_start */
    .align 8
entry_tag:
    .short 3                    /* MULTIBOOT_HEADER_TAG_ENTRY_ADDRESS */
    .short 0                    /* flags */
    .long  entry_tag_end - entry_tag
    .long  _start               /* entry_addr */
entry_tag_end:

    /* End tag */
    .align 8
    .short 0
    .short 0
    .long 8
multiboot_header_end:

/*
 * 32-bit entry point
 *
 * GRUB enters here in 32-bit protected mode with:
 *   EAX = Multiboot2 magic (0x36D76289) — BIOS GRUB only; UEFI GRUB may not set this
 *   EBX = pointer to Multiboot2 information structure
 */
.section .text.boot32
.code32
.global _start
_start:
    cli

    /* Early-entry diagnostic: reinit COM1 and emit "KEX\r\n" as a
     * boot-loader handoff breadcrumb. We don't assume the UART was
     * left in a usable state by the previous bootloader (kexec may
     * leave it gated; GRUB EFI may have disabled it during
     * ExitBootServices). The reinit macro is shared with
     * bzimage_entry.S via com1_uart_init.inc. */
    COM1_UART_REINIT
    /* Macro leaves %dx = 0x3F8 (THR). Emit the burst. No busy-wait
     * on TX-ready — the 16-byte FIFO absorbs short bursts. */
    mov $0x4B, %al          /* 'K' */
    out %al, %dx
    mov $0x45, %al          /* 'E' */
    out %al, %dx
    mov $0x58, %al          /* 'X' */
    out %al, %dx
    mov $0x0D, %al          /* '\r' */
    out %al, %dx
    mov $0x0A, %al          /* '\n' */
    out %al, %dx

    /* Save multiboot info pointer for later */
    mov %ebx, multiboot_ptr

    /* Set up 32-bit stack */
    mov $stack_top, %esp

    /*
     * Skip Multiboot2 magic validation.
     * GRUB EFI does not reliably pass 0x36D76289 in EAX.
     * The multiboot info pointer in EBX is still valid.
     */

    /* Check CPUID support */
    pushfl
    pop %eax
    mov %eax, %ecx
    xor $0x200000, %eax
    push %eax
    popfl
    pushfl
    pop %eax
    push %ecx
    popfl
    cmp %ecx, %eax
    je halt32

    /* Check long mode support.
     *
     * Pathological VM case: a misbehaving virtualizer could pass the
     * `cmp $0x80000001, %eax; jb halt32` check (returns >= 0x80000001
     * in eax for the extended-leaf max) but then return garbage in
     * EDX for leaf 0x80000001. If bit 29 happens to be set in that
     * garbage we proceed into long-mode setup, write CR0.PG, and
     * jump to %cs:%eip in long mode — which immediately #UDs on a
     * non-LM-capable CPU. There is no way to defend further from
     * here without an out-of-band oracle. Real hardware reports the
     * LM bit truthfully; QEMU/KVM/Hyper-V do too. Accepted risk. */
    mov $0x80000000, %eax
    cpuid
    cmp $0x80000001, %eax
    jb halt32
    mov $0x80000001, %eax
    cpuid
    test $0x20000000, %edx
    jz halt32

    /*
     * Set up page tables for identity mapping first 4GB.
     * Uses 2MB pages: 4 PD pages × 512 entries = 2048 × 2MB = 4GB.
     * These are boot tables: vmm_init() replaces them with the kernel's own,
     * which cover all RAM and make only the kernel's code executable (#1693).
     */

    /* Zero the boot tables (PML4 + PDPT + 4 PD pages = 6 pages) */
    mov $boot_pml4, %edi
    xor %eax, %eax
    mov $(4096 * 6 / 4), %ecx
    rep stosl

    /* PML4[0] -> PDPT */
    mov $boot_pml4, %edi
    mov $boot_pdpt, %eax
    or $0x3, %eax
    mov %eax, (%edi)

    /* PDPT[0..3] -> PD[0..3] (4 entries, each covering 1GB) */
    mov $boot_pdpt, %edi
    mov $boot_pd, %eax
    or $0x3, %eax
    mov $4, %ecx
2:  mov %eax, (%edi)
    add $4096, %eax         /* Next PD page (4KB apart) */
    add $8, %edi            /* Next PDPT entry (8 bytes) */
    dec %ecx
    jnz 2b

    /* Fill PD[0..3] with 2048 x 2MB pages (4GB identity mapping) */
    mov $boot_pd, %edi
    mov $0x83, %eax        /* Present + Writable + 2MB */
    mov $2048, %ecx         /* 4 × 512 entries */
1:  mov %eax, (%edi)
    add $0x200000, %eax
    add $8, %edi
    dec %ecx
    jnz 1b

    /* Enable PAE (CR4 bit 5) + SSE FXSAVE/FXRSTOR (CR4.OSFXSR, bit 9)
     * + unmasked SSE exceptions (CR4.OSXMMEXCPT, bit 10).
     * OSFXSR + OSXMMEXCPT are required for any SSE instruction at
     * CPL=0 to execute without #UD / #NM. The inline-asm SSE kernels
     * in runtime/src/inference/ops.rs (C1 / P3-1) rely on this. */
    mov %cr4, %eax
    or $0x620, %eax
    mov %eax, %cr4

    /* Load PML4 into CR3 */
    mov $boot_pml4, %eax
    mov %eax, %cr3

    /* Enable long mode in EFER MSR */
    mov $0xC0000080, %ecx
    rdmsr
    or $0x100, %eax
    wrmsr

    /* Enable paging (PG bit 31), set MP (bit 1), clear EM (bit 2).
     * MP/EM control how x87 and SSE are trapped — EM=0 means don't
     * emulate (SSE executes natively), MP=1 means monitor coprocessor
     * writes (required for FXSAVE). PE (bit 0) is already set. */
    mov %cr0, %eax
    and $~0x4, %eax
    or  $0x80000003, %eax
    mov %eax, %cr0

    /*
     * Load 64-bit GDT.
     *
     * This LGDT runs in 32-bit protected mode and reads a 6-byte
     * pseudo-descriptor (2-byte limit + 4-byte base). The kernel is
     * linked at 1 MiB (see kernel-x86_64.ld), so the GDT base always
     * fits in 32 bits; the CPU zero-extends it into the 64-bit GDTR
     * when entering IA-32e mode, and the far jump below changes only
     * CS. No 64-bit-mode reload is needed. A reload would only become
     * mandatory if the kernel moved to a higher-half mapping (GDT VA
     * above 4 GiB). See docs/x86-64-port.md §GDT-and-Segments and
     * GitHub issue #73.
     */
    lgdt gdt64_ptr

    /* Far jump to 64-bit code */
    ljmp $0x08, $entry64

halt32:
    hlt
    jmp halt32

/*
 * 64-bit GDT. The Accessed bit (bit 0 of 0x9B and 0x93) is set in advance:
 * the CPU sets it when it loads a segment and finds it clear, and the kernel
 * maps this table read-only later (#1693), so a load after that could fault.
 * A precaution: today both bits would be set before the table is read-only.
 */
.section .rodata.gdt
.align 16
gdt64:
    .quad 0                         /* Null */
    .quad 0x00AF9B000000FFFF        /* Code64: base=0, limit=0xFFFFF, DPL=0, Code, 64-bit */
    .quad 0x00CF93000000FFFF        /* Data64: base=0, limit=0xFFFFF, DPL=0, Data */
gdt64_end:

.align 4
.global gdt64_ptr
gdt64_ptr:
    .word gdt64_end - gdt64 - 1
    .long gdt64

/*
 * Multiboot info pointer (accessible from 64-bit code)
 */
.section .data
.global multiboot_ptr
multiboot_ptr:
    .long 0

.section .note.GNU-stack, "", @progbits
