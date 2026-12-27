/*
 * x86_memmap.h - usable RAM from the Multiboot2 memory map (#1553)
 */
#ifndef SLMOS_ARCH_X86_64_MEMMAP_H
#define SLMOS_ARCH_X86_64_MEMMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Regions handed to the page allocator. Firmware maps have a few to a few
 * dozen usable entries; past this bound the smallest regions are dropped. */
#define X86_MAX_RAM_REGIONS 128

struct x86_ram_region {
    uintptr_t start;        /* page-aligned */
    uintptr_t end;          /* page-aligned, exclusive */
};

/*
 * Pure: the whole pages of [lo, hi) that the map marks available (type 1)
 * and that no entry of another type touches. Entries may be unsorted and
 * may overlap; adjacent ones are joined.
 *
 * Writes at most `max` regions, none of them empty and no two overlapping,
 * and returns how many. With more regions than that the largest are kept
 * (the order of `out` is then not ascending) and *dropped_pages is the
 * number of pages left out. A missing map gives 0.
 */
size_t x86_memmap_regions(const void *mb2_info, uintptr_t lo, uintptr_t hi,
                          struct x86_ram_region *out, size_t max,
                          uint64_t *dropped_pages);

/* Pure: end of the highest type-1 entry; 0 without a map. */
uintptr_t x86_memmap_ram_end(const void *mb2_info);

/*
 * The regions pmm_init adds: x86_memmap_regions() on this boot's map, or
 * the whole of [lo, hi) when the loader gave no map (vmm_init then assumed
 * 1 GB of RAM). Warns when regions were dropped.
 */
size_t x86_ram_regions(uintptr_t lo, uintptr_t hi,
                       struct x86_ram_region *out, size_t max);

/* End of RAM, capped at what vmm_init mapped. Set by vmm_init. */
extern uintptr_t x86_detected_ram_end;
/* It came from the loader's map; false: no map, or none with usable RAM, and
 * about 1 GB is assumed. */
extern bool x86_ram_end_from_map;
/* That as text, for the boot log and the `dtb` command. */
const char *x86_ram_end_source(void);

/*
 * Identity-map the first `gb` GB (4 to 20) in the kernel's own page tables,
 * executable only inside the kernel image, and switch this CPU to them
 * (#1693, vmm_x86.c). Called once by vmm_init, before any AP starts.
 */
void x86_kernel_map_init(uint64_t gb);

/* The page tables an AP needs while it leaves real mode: 4 GB, all of it
 * executable (entry64.S). */
extern uint64_t boot_pml4[];

#endif /* SLMOS_ARCH_X86_64_MEMMAP_H */
