/*
 * vmm_x86.c - the kernel's x86-64 page tables
 *
 * x86_kernel_map_init() builds the identity map that every CPU runs on:
 * write-back, with only the kernel's code executable, and its code and
 * constants read-only (#1693).
 * vmm_map_region() adds device registers above it (#1564): firmware may put
 * a 64-bit PCI BAR far above the RAM.
 */

#include "platform.h"

#if defined(PLATFORM_X86_64)

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpuid.h"
#include "debug.h"
#include "pmm.h"
#include "spinlock.h"
#include "vmm.h"
#include "x86_memmap.h"

#define X86_PTE_PRESENT     (1ULL << 0)
#define X86_PTE_WRITE       (1ULL << 1)
#define X86_PTE_PWT         (1ULL << 3)
#define X86_PTE_PCD         (1ULL << 4)
#define X86_PTE_2MB         (1ULL << 7)
#define X86_PTE_ADDR_MASK   0x000FFFFFFFFFF000ULL

/* PCD + PWT selects PAT entry 3, which is UC at reset and in Linux's PAT
 * layout (a kexec entry). UC in the page table wins over any MTRR type. */
#define X86_PTE_DEVICE_2MB  (X86_PTE_PRESENT | X86_PTE_WRITE | \
                             X86_PTE_PWT | X86_PTE_PCD | X86_PTE_2MB)

#define X86_PTE_NX          (1ULL << 63)

#define BLOCK_2MB           (1ULL << 21)

#define MSR_EFER            0xC0000080U
#define EFER_NXE            (1U << 11)
#define CR4_LA57            (1ULL << 12)
#define CR0_WP              (1ULL << 16)

/* entry64.S. Every CPU runs on pml4. */
extern uint64_t pml4[], pdpt[], pd[];
extern uint64_t boot_pdpt[], boot_pd[];
#define IMAGE_EDGE_TABLES 3     /* entry64.S reserves this many */
extern uint64_t pt_image_edge[IMAGE_EDGE_TABLES][512];

/* Where the permissions change in RAM; the linker scripts align all three to
 * a page. The writable data has the permissions of the RAM after it. */
extern char KERNEL_PHYS[], __rodata_start[], __data_start[];
#define CODE_START          ((uint64_t)(uintptr_t)KERNEL_PHYS)
#define CONST_START         ((uint64_t)(uintptr_t)__rodata_start)
#define DATA_START          ((uint64_t)(uintptr_t)__data_start)

/* EFER_NXE, or 0 on a CPU without no-execute pages. ap_trampoline.S reads it. */
uint32_t x86_efer_nxe;

static spinlock_t map_lock = SPINLOCK_INIT;

/* The bit that makes a page not executable, 0 when the CPU has none (the
 * bit is then reserved). */
static uint64_t nx_bit(void)
{
    return x86_efer_nxe != 0 ? X86_PTE_NX : 0;
}

/* The permission bits for the page at `pa` (#1693). */
static uint64_t ram_bits(uint64_t pa)
{
    if (pa < CODE_START || pa >= DATA_START) {
        return X86_PTE_PRESENT | X86_PTE_WRITE | nx_bit();
    }
    return X86_PTE_PRESENT | (pa < CONST_START ? 0 : nx_bit());
}

/* The page-directory entry for the 2 MB at `pa`: one page, or a page table
 * when the permissions change inside it. */
static uint64_t make_pd_entry(uint64_t pa)
{
    static uint32_t edge_tables_used;
    const uint64_t edges[] = { CODE_START, CONST_START, DATA_START };
    bool split = false;

    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        split = split || (edges[i] > pa && edges[i] < pa + BLOCK_2MB);
    }
    if (!split) {
        return pa | X86_PTE_2MB | ram_bits(pa);
    }

    if (edge_tables_used >= IMAGE_EDGE_TABLES) {
        panic("VMM: no page table left for the edges of the image");
    }
    uint64_t *pt = pt_image_edge[edge_tables_used++];
    for (uint64_t i = 0; i < 512; i++) {
        const uint64_t page = pa + i * PAGE_SIZE;
        pt[i] = page | ram_bits(page);
    }
    return (uint64_t)(uintptr_t)pt | X86_PTE_PRESENT | X86_PTE_WRITE;
}

void x86_kernel_map_init(uint64_t gb)
{
    const uint64_t table = X86_PTE_PRESENT | X86_PTE_WRITE;
    uint32_t eax, ebx, ecx, edx;

    x86_cpuid(0x80000001U, &eax, &ebx, &ecx, &edx);
    x86_efer_nxe = (edx & (1U << 20)) != 0 ? EFER_NXE : 0;
    if (x86_efer_nxe == 0) {
        WARN("VMM: this CPU has no NX bit; all memory stays executable");
    }

    memset(pml4, 0, PAGE_SIZE);
    memset(pdpt, 0, PAGE_SIZE);
    pml4[0] = (uint64_t)(uintptr_t)pdpt | table;
    for (uint64_t i = 0; i < gb; i++) {
        pdpt[i] = (uint64_t)(uintptr_t)&pd[i * 512] | table;
    }
    for (uint64_t i = 0; i < gb * 512; i++) {
        pd[i] = make_pd_entry(i * BLOCK_2MB);
    }

    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    if ((cr4 & CR4_LA57) != 0) {
        /* Only a kexec from a Linux with 5-level paging leaves this set, and
         * it can't be cleared in long mode. */
        panic("VMM: entered with 5-level paging, which is not supported");
    }

    /* NXE before CR3: without it NX is a reserved bit, and using an entry
     * that has it set faults. */
    __asm__ volatile("rdmsr" : "=a"(eax), "=d"(edx) : "c"(MSR_EFER));
    __asm__ volatile("wrmsr" :: "a"(eax | x86_efer_nxe), "d"(edx), "c"(MSR_EFER));
    __asm__ volatile("mov %0, %%cr3" :: "r"(pml4) : "memory");

    /* Without WP the kernel may write to read-only pages. The other CPUs set
     * it in ap_trampoline.S. */
    uint64_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %0, %%cr0" :: "r"(cr0 | CR0_WP) : "memory");

    /* The boot tables are free now. The APs start on them, and a bzImage
     * entry never filled them (it arrives on the loader's tables). */
    memset(boot_pml4, 0, PAGE_SIZE);
    memset(boot_pdpt, 0, PAGE_SIZE);
    boot_pml4[0] = (uint64_t)(uintptr_t)boot_pdpt | table;
    for (uint64_t i = 0; i < 4; i++) {
        boot_pdpt[i] = (uint64_t)(uintptr_t)&boot_pd[i * 512] | table;
    }
    for (uint64_t i = 0; i < 4 * 512; i++) {
        boot_pd[i] = (i * BLOCK_2MB) | table | X86_PTE_2MB;
    }
}

/* First address an identity mapping cannot reach: the end of the CPU's
 * physical address space or of the lower canonical half. */
static uint64_t identity_limit(void)
{
    uint32_t eax, ebx, ecx, edx;
    uint32_t bits = 36;         /* when the CPU does not say */

    x86_cpuid(0x80000000U, &eax, &ebx, &ecx, &edx);
    if (eax >= 0x80000008U) {
        x86_cpuid(0x80000008U, &eax, &ebx, &ecx, &edx);
        bits = eax & 0xFF;
    }
    return 1ULL << (bits < 47 ? bits : 47);
}

/* The table that *entry points to, allocated when there is none. The kernel
 * makes no 1 GB pages, so a present entry is always a table. */
static uint64_t *next_table(uint64_t *entry)
{
    if (!(*entry & X86_PTE_PRESENT)) {
        uint64_t *table = pmm_alloc_pages(1);
        if (table == NULL) {
            return NULL;
        }
        memset(table, 0, PAGE_SIZE);
        /* Release: another CPU's page walk must not see the entry before
         * the cleared table. */
        uint64_t e = (uint64_t)(uintptr_t)table | X86_PTE_PRESENT | X86_PTE_WRITE;
        __atomic_store_n(entry, e, __ATOMIC_RELEASE);
    }
    return (uint64_t *)(uintptr_t)(*entry & X86_PTE_ADDR_MASK);
}

/*
 * Map device registers, uncached. x86-64 supports only identity mappings of
 * device memory: anything else returns -1.
 *
 * A 2 MB page that is already mapped is left as it is. Inside the boot
 * identity map that means a write-back page, where the firmware's MTRRs
 * decide the memory type, as for every BAR below 4 GB.
 *
 * Only entries that were not present change, and a CPU never caches those,
 * so no TLB flush is needed here or on another CPU (Intel SDM Vol 3A
 * 4.10.4.3). When the page allocator runs out the pages mapped so far stay.
 */
int vmm_map_region(uint64_t virt, uint64_t phys, uint64_t size, uint32_t flags)
{
    uint64_t limit = identity_limit();

    if (virt != phys || (phys & (BLOCK_2MB - 1)) != 0 || size == 0 ||
        !(flags & (VMM_FLAG_DEVICE | VMM_FLAG_NOCACHE)) ||
        phys >= limit || size > limit - phys) {
        ERROR("vmm_map_region: cannot map 0x%lx -> 0x%lx, size 0x%lx, flags 0x%x",
              (unsigned long)virt, (unsigned long)phys, (unsigned long)size, flags);
        return -1;
    }

    int ret = 0;
    irq_flags_t irq = spin_lock_irqsave(&map_lock);
    for (uint64_t addr = phys; addr < phys + size; addr += BLOCK_2MB) {
        uint64_t *l3 = next_table(&pml4[(addr >> 39) & 511]);
        uint64_t *l2 = l3 ? next_table(&l3[(addr >> 30) & 511]) : NULL;
        if (l2 == NULL) {
            ret = -1;
            break;
        }
        uint64_t *entry = &l2[(addr >> 21) & 511];
        if (!(*entry & X86_PTE_PRESENT)) {
            __atomic_store_n(entry, addr | X86_PTE_DEVICE_2MB | nx_bit(), __ATOMIC_RELEASE);
        }
    }
    spin_unlock_irqrestore(&map_lock, irq);

    if (ret != 0) {
        ERROR("vmm_map_region: no memory for page tables at 0x%lx", (unsigned long)phys);
    }
    return ret;
}

/* Unmapping is not supported: it would need a TLB flush on every CPU. */
int vmm_unmap_block(uint64_t virt)
{
    (void)virt;
    return -1;
}

/* The identity map is the only view of the image. */
bool vmm_touches_code_or_constants(uint64_t virt, uint64_t len)
{
    return virt < CODE_START ? len > CODE_START - virt : virt < DATA_START;
}

#endif /* PLATFORM_X86_64 */
