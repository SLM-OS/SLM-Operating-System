/*
 * x86_memmap.c - usable RAM from the Multiboot2 memory map (#1553)
 *
 * The range from the kernel to the end of RAM is not all RAM: it holds
 * ACPI tables, firmware areas and, with RAM above 4 GB, the device window
 * below 4 GB. Only the type-1 (available) parts may reach the page
 * allocator, which writes its list links into every free block.
 */

#include "platform.h"

#if defined(PLATFORM_X86_64)

#include "x86_memmap.h"
#include "debug.h"
#include "pmm.h"

#define MB2_TAG_END         0
#define MB2_TAG_MMAP        6
#define MB2_MMAP_AVAILABLE  1

struct mb2_mmap {
    const uint8_t *first;
    size_t count;
    uint32_t entry_size;
};

struct mb2_entry {
    uint64_t start;
    uint64_t end;
    uint32_t type;
};

/* Locate the memory map tag. False when there is none, or it holds no
 * whole entry. Never reads past the sizes the structure states. */
static bool find_mmap(const void *mb2_info, struct mb2_mmap *map)
{
    if (!mb2_info) {
        return false;
    }
    const uint8_t *info = mb2_info;
    uint64_t total = *(const uint32_t *)info;

    for (uint64_t off = 8; off + 8 <= total; ) {
        uint32_t type = *(const uint32_t *)(info + off);
        uint64_t size = *(const uint32_t *)(info + off + 4);
        if (type == MB2_TAG_END || size < 8) {
            break;
        }
        if (type == MB2_TAG_MMAP) {
            if (size > total - off) {
                size = total - off;
            }
            if (size < 16) {
                return false;
            }
            map->entry_size = *(const uint32_t *)(info + off + 8);
            if (map->entry_size < 24) {
                return false;
            }
            map->first = info + off + 16;
            map->count = (size_t)((size - 16) / map->entry_size);
            return map->count > 0;
        }
        off += (size + 7) & ~(uint64_t)7;
    }
    return false;
}

static struct mb2_entry get_entry(const struct mb2_mmap *map, size_t i)
{
    const uint8_t *e = map->first + i * map->entry_size;
    uint64_t base = *(const uint64_t *)e;
    uint64_t len = *(const uint64_t *)(e + 8);
    struct mb2_entry r = {
        .start = base,
        .end = len > UINT64_MAX - base ? UINT64_MAX : base + len,
        .type = *(const uint32_t *)(e + 16),
    };
    return r;
}

uintptr_t x86_memmap_ram_end(const void *mb2_info)
{
    struct mb2_mmap map;
    uint64_t highest = 0;

    if (!find_mmap(mb2_info, &map)) {
        return 0;
    }
    for (size_t i = 0; i < map.count; i++) {
        struct mb2_entry e = get_entry(&map, i);
        if (e.type == MB2_MMAP_AVAILABLE && e.end > e.start && e.end > highest) {
            highest = e.end;
        }
    }
    return (uintptr_t)highest;
}

/* Whether `pos` is usable, and the next address above it (at most `hi`)
 * where that can change: the nearest start or end of any entry. */
static bool usable_at(const struct mb2_mmap *map, uint64_t pos, uint64_t hi,
                      uint64_t *next)
{
    bool available = false, reserved = false;

    *next = hi;
    for (size_t i = 0; i < map->count; i++) {
        struct mb2_entry e = get_entry(map, i);
        if (e.end <= pos || e.end == e.start) {
            continue;
        }
        if (e.start > pos) {
            if (e.start < *next) {
                *next = e.start;
            }
            continue;
        }
        if (e.end < *next) {
            *next = e.end;
        }
        if (e.type == MB2_MMAP_AVAILABLE) {
            available = true;
        } else {
            reserved = true;
        }
    }
    return available && !reserved;
}

static uint64_t region_pages(const struct x86_ram_region *r)
{
    return (r->end - r->start) >> PAGE_SHIFT;
}

/* Store the whole pages of [start, end). When `out` is full the smallest
 * region, stored or new, is dropped and counted. */
static size_t store_region(struct x86_ram_region *out, size_t n, size_t max,
                           uint64_t start, uint64_t end, uint64_t *dropped)
{
    if (start > UINT64_MAX - (PAGE_SIZE - 1)) {
        return n;
    }
    struct x86_ram_region r = {
        .start = (uintptr_t)PAGE_ALIGN_UP(start),
        .end = (uintptr_t)PAGE_ALIGN_DOWN(end),
    };
    if (r.start >= r.end) {
        return n;
    }
    if (n < max) {
        out[n] = r;
        return n + 1;
    }
    size_t small = max;             /* max: the new region itself */
    uint64_t pages = region_pages(&r);
    for (size_t i = 0; i < max; i++) {
        if (region_pages(&out[i]) < pages) {
            small = i;
            pages = region_pages(&out[i]);
        }
    }
    *dropped += pages;
    if (small < max) {
        out[small] = r;
    }
    return n;
}

size_t x86_memmap_regions(const void *mb2_info, uintptr_t lo, uintptr_t hi,
                          struct x86_ram_region *out, size_t max,
                          uint64_t *dropped_pages)
{
    struct mb2_mmap map;
    uint64_t dropped = 0, run_start = 0;
    bool in_run = false;
    size_t n = 0;

    if (find_mmap(mb2_info, &map)) {
        uint64_t next;
        for (uint64_t pos = lo; pos < hi; pos = next) {
            bool usable = usable_at(&map, pos, hi, &next);
            if (usable && !in_run) {
                run_start = pos;
            } else if (!usable && in_run) {
                n = store_region(out, n, max, run_start, pos, &dropped);
            }
            in_run = usable;
        }
        if (in_run) {
            n = store_region(out, n, max, run_start, hi, &dropped);
        }
    }
    if (dropped_pages) {
        *dropped_pages = dropped;
    }
    return n;
}

size_t x86_ram_regions(uintptr_t lo, uintptr_t hi,
                       struct x86_ram_region *out, size_t max)
{
    extern uint32_t multiboot_info_addr;
    const void *info = (const void *)(uintptr_t)multiboot_info_addr;
    uint64_t dropped;

    if (x86_memmap_ram_end(info) == 0) {
        WARN("x86: no usable RAM in the boot loader's memory map; assuming "
             "0x%lx-0x%lx", (unsigned long)lo, (unsigned long)hi);
        if (max == 0 || lo >= hi) {
            return 0;
        }
        out[0].start = lo;
        out[0].end = hi;
        return 1;
    }
    size_t n = x86_memmap_regions(info, lo, hi, out, max, &dropped);
    if (dropped) {
        WARN("x86: memory map has more than %lu usable regions; %lu pages of "
             "the smallest are not used", (unsigned long)max,
             (unsigned long)dropped);
    }
    return n;
}

#endif /* PLATFORM_X86_64 */
