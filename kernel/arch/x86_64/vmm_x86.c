/*
 * vmm_x86.c - mapping device registers above the x86-64 identity map (#1564)
 *
 * vmm_init() (platform_x86.c) maps 4 GB, or the end of RAM plus 2 GB, as
 * write-back 2 MB pages. Firmware may put a 64-bit PCI BAR far above that.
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

#define BLOCK_2MB           (1ULL << 21)

extern uint64_t pml4[];         /* entry64.S; every CPU runs on it */

static spinlock_t map_lock = SPINLOCK_INIT;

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
        uint64_t *pdpt = next_table(&pml4[(addr >> 39) & 511]);
        uint64_t *pd = pdpt ? next_table(&pdpt[(addr >> 30) & 511]) : NULL;
        if (pd == NULL) {
            ret = -1;
            break;
        }
        uint64_t *entry = &pd[(addr >> 21) & 511];
        if (!(*entry & X86_PTE_PRESENT)) {
            __atomic_store_n(entry, addr | X86_PTE_DEVICE_2MB, __ATOMIC_RELEASE);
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

#endif /* PLATFORM_X86_64 */
