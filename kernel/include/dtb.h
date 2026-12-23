/*
 * dtb.h - Device Tree Blob (DTB) Parser
 *
 * Minimal parser for Flattened Device Tree (FDT) format.
 * Extracts hardware configuration from DTB passed by bootloader/QEMU.
 *
 * References:
 * - Devicetree Specification v0.4: https://devicetree.org/
 * - Linux kernel: scripts/dtc/libfdt/
 */

#ifndef DTB_H
#define DTB_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ============================================================================
 * FDT Header Constants
 * ============================================================================ */

#define FDT_MAGIC           0xd00dfeed  /* Big-endian magic number */
#define FDT_VERSION         17          /* Minimum supported version */

/* Structure block tokens */
#define FDT_BEGIN_NODE      0x01
#define FDT_END_NODE        0x02
#define FDT_PROP            0x03
#define FDT_NOP             0x04
#define FDT_END             0x09

/* ============================================================================
 * FDT Header Structure
 *
 * All fields are big-endian (need byte swap on LE ARM64).
 * ============================================================================ */

struct fdt_header {
    uint32_t magic;             /* FDT_MAGIC */
    uint32_t totalsize;         /* Total size of DTB */
    uint32_t off_dt_struct;     /* Offset to structure block */
    uint32_t off_dt_strings;    /* Offset to strings block */
    uint32_t off_mem_rsvmap;    /* Offset to memory reservation block */
    uint32_t version;           /* DTB version */
    uint32_t last_comp_version; /* Last compatible version */
    uint32_t boot_cpuid_phys;   /* Physical CPU ID of boot processor */
    uint32_t size_dt_strings;   /* Size of strings block */
    uint32_t size_dt_struct;    /* Size of structure block */
};

/* ============================================================================
 * Parsed Platform Info
 *
 * Contains extracted hardware configuration from DTB.
 * Falls back to platform.h defaults if parsing fails.
 * ============================================================================ */

typedef struct {
    /* Memory */
    uint64_t ram_base;          /* Physical RAM base address */
    uint64_t ram_size;          /* RAM size in bytes */

    /* UART */
    uint64_t uart_base;         /* UART base address */
    uint32_t uart_irq;          /* UART interrupt number */

    /* GIC (Generic Interrupt Controller) */
    uint64_t gic_dist_base;     /* GIC distributor base */
    uint64_t gic_cpu_base;      /* GIC CPU interface base */

    /* CPUs */
    uint32_t cpu_count;         /* Number of CPU cores */

    /* Timer */
    uint32_t timer_irq;         /* Timer interrupt (PPI) */

    /* Status */
    bool valid;                 /* True if parsing succeeded */
} fdt_info_t;

/* ============================================================================
 * Error Codes
 * ============================================================================ */

#define FDT_OK              0
#define FDT_ERR_BADMAGIC    -1  /* Invalid magic number */
#define FDT_ERR_BADVERSION  -2  /* Unsupported version */
#define FDT_ERR_BADSTRUCT   -3  /* Malformed structure block */
#define FDT_ERR_NOTFOUND    -4  /* Node/property not found */
#define FDT_ERR_BADPTR      -5  /* NULL pointer */
#define FDT_ERR_BADRANGE    -6  /* Blob outside its region, or over the kernel */
#define FDT_ERR_TOOBIG      -7  /* Blob does not fit the copy buffer */

/* ============================================================================
 * Firmware-supplied side-band info (parsed at dtb_parse time)
 * ============================================================================ */

/* /memreserve/ entry from the FDT header reserve map. Firmware uses these
 * to declare physical regions the kernel must NOT allocate from — typically
 * VPU / firmware-shared carveouts. */
typedef struct {
    uint64_t addr;
    uint64_t size;
} dtb_memreserve_t;

#define DTB_MAX_MEMRESERVES 8

/*
 * Largest DTB blob totalsize SLM-OS accepts as the blob's range (2 MB).
 * Real blobs are far smaller (Jetson about 1 MB, QEMU virt 1 MB, Pi 5 under
 * 100 KB), and vmm_map_firmware_dtb maps at most 2 MB. A larger totalsize
 * is a corrupt header: dtb_get_blob_range rejects it, so the PMM does not
 * carve up to 4 GB out of the heap on its word.
 */
#define DTB_MAX_BLOB_SIZE (2u * 1024u * 1024u)

/* /chosen entropy + bootloader metadata. Populated by dtb_parse. */
typedef struct {
    /* Firmware-supplied entropy. Each `*_len` is the byte length actually
     * read from the DTB; the `rng_seed` / `kaslr_seed` arrays may hold a
     * partial copy if the source property exceeds the static buffer.
     * Zero `_len` means the property was absent or unreadable. */
    uint8_t  rng_seed[64];
    uint32_t rng_seed_len;
    uint8_t  kaslr_seed[16];
    uint32_t kaslr_seed_len;

    /* Bootloader metadata (Pi firmware /chosen/bootloader). Strings are
     * NUL-terminated; numerics are 0 when absent. */
    char     bootloader_version[80];
    uint32_t bootloader_capabilities;
    uint32_t bootloader_build_timestamp;
    uint32_t bootloader_update_timestamp;

    /* Kernel command line — /chosen/bootargs. Populated from
     * cmdline.txt by the Pi 5 firmware (and from -append on QEMU).
     * NUL-terminated; empty when the property is absent.
     *
     * Sizing note: Pi 5 firmware silently prepends ~225 bytes of
     * standard args (reboot=w coherent_pool=1M 8250.nr_uarts=N
     * pci=pcie_bus_safe cgroup_disable=memory numa_policy=interleave
     * nvme.max_host_mem_size_mb=0 smsc95xx.macaddr=... vc_mem.mem_*=...)
     * AHEAD of cmdline.txt content. A 1024-byte buffer leaves ~800 B
     * for user tokens — comfortably above anything we'd reasonably
     * type. Truncation past the buffer is silent — any caller that
     * runs out of room before finding its key should look at
     * sizeof(bootargs). Verified empirically on pi-5-1 with Pi
     * firmware capabilities=0x7f, 2026-05-10. */
    char     bootargs[1024];
} dtb_chosen_t;

/* ============================================================================
 * Public Functions
 * ============================================================================ */

/*
 * Parse a Device Tree Blob and extract platform info.
 *
 * @param dtb   Pointer to DTB in memory (from bootloader)
 * @param info  Output structure for parsed values
 * @return      FDT_OK on success, negative error code on failure
 *
 * On failure, info->valid is set to false and platform.h defaults
 * should be used instead.
 */
int dtb_parse(const void *dtb, fdt_info_t *info);

/*
 * Print parsed DTB info to UART for debugging.
 *
 * @param info  Parsed platform info structure
 */
void dtb_print_info(const fdt_info_t *info);

/*
 * Get the global parsed FDT info.
 *
 * This returns a pointer to the fdt_info_t populated during boot.
 * If DTB parsing failed, the structure contains platform.h defaults.
 *
 * @return  Pointer to global fdt_info_t (never NULL)
 */
const fdt_info_t *dtb_get_info(void);

/*
 * Get the raw (firmware-supplied) DTB blob pointer.
 *
 * This is the pointer that was passed to `dtb_parse` at boot — the
 * beginning of the flattened tree, ready to hand to `fdt_init` for
 * path-based lookup. Returns NULL if dtb_parse was never called
 * successfully (e.g. x86-64 with no DTB, or bad-magic failure).
 *
 * Backed by a file-static set by `dtb_parse`. The firmware places
 * the DTB at a fixed physical address that stays valid for the
 * lifetime of the kernel, so the returned pointer is stable.
 */
const void *dtb_get_blob(void);

/*
 * Validate DTB header only (quick check).
 *
 * @param dtb  Pointer to DTB in memory
 * @return     FDT_OK if valid header, negative error code otherwise
 */
int dtb_validate(const void *dtb);

/*
 * Get the firmware-supplied /memreserve/ list. Filled in by dtb_parse.
 *
 * Copies up to `max` entries into `out` and returns the number written.
 * Returns 0 if the DTB had no reserve map or dtb_parse hasn't run.
 * Entries are physical [addr, addr+size) regions — pass to PMM init so
 * those pages are never handed out.
 */
int dtb_get_memreserves(dtb_memreserve_t *out, int max);

/*
 * Physical range of the DTB blob itself: its address as handed over by the
 * boot path and the header's totalsize. Returns false when no blob has been
 * parsed (or on x86-64, which has none), or when the header's magic is wrong
 * or its totalsize is 0 or above DTB_MAX_BLOB_SIZE. The PMM reserves this range (#1244):
 * nothing in the blob's own reserve map covers the blob, and a loader may
 * put it anywhere in RAM, including right after the kernel image.
 */
bool dtb_get_blob_range(uint64_t *addr, uint64_t *size);

/*
 * Get the firmware-supplied /chosen entropy + bootloader info. Returns
 * a stable pointer to a static struct populated by dtb_parse. All fields
 * are zero when the corresponding DTB property is absent.
 */
const dtb_chosen_t *dtb_get_chosen(void);

/* ============================================================================
 * Finding a DTB that was not handed over in x0 (QEMU virt, #1788)
 * ============================================================================ */

/*
 * Check a candidate DTB header found at physical address `pa` without
 * trusting it. `hdr` is a copy of the 40-byte header (the caller reads it
 * from `pa`). The blob must:
 *   - have FDT_MAGIC and version >= FDT_VERSION;
 *   - have a totalsize of at least the header and at most
 *     DTB_MAX_BLOB_SIZE, lying wholly inside [region_lo, region_hi);
 *   - not overlap [excl_lo, excl_hi) (the kernel image; pass excl_lo ==
 *     excl_hi for none);
 *   - have the reserve map, structure and strings blocks after the
 *     header, aligned, inside totalsize, with the reserve map (room for
 *     its terminator at least) before the structure block, and the
 *     strings block overlapping neither the structure block nor that
 *     terminator slot (dtb_check_struct checks it against the whole map).
 * On FDT_OK, *out_used is the number of bytes from the start of the blob
 * to the end of its last block, rounded up to 8: what a packed copy needs
 * (QEMU's virt blob has a totalsize of 1 MB and uses about 8 KB).
 * Returns FDT_OK, FDT_ERR_BADMAGIC, FDT_ERR_BADVERSION, FDT_ERR_BADSTRUCT
 * or FDT_ERR_BADRANGE.
 */
int dtb_check_header(const struct fdt_header *hdr, uint64_t pa,
                     uint64_t region_lo, uint64_t region_hi,
                     uint64_t excl_lo, uint64_t excl_hi,
                     uint32_t *out_used);

/*
 * Walk a blob's structure block with every read bounds-checked: tokens
 * inside the block, node names NUL-terminated inside it, property values
 * inside it, property names inside the strings block, nodes balanced,
 * one root node, and an FDT_END at depth 0. The reserve map must be
 * (0, 0)-terminated before the structure block and must not overlap the
 * strings block. The header must already have
 * passed dtb_check_header (or dtb_validate plus a strings-block check).
 * Returns FDT_OK or FDT_ERR_BADSTRUCT.
 */
int dtb_check_struct(const void *blob);

/* A place a loader may have left a DTB: its physical address and the
 * region the whole blob must lie in. */
struct dtb_candidate {
    uint64_t    pa;
    uint64_t    region_lo;
    uint64_t    region_hi;
    const char *where;          /* for the boot line */
};

/*
 * Try each candidate in order: read its header from physical memory,
 * check it (dtb_check_header, with [excl_lo, excl_hi) excluded), copy its
 * used bytes into `dst` (8-byte aligned, `cap` bytes), set the copy's
 * totalsize to that size and check the copy (dtb_check_struct). Returns
 * `dst` for the first candidate that passes, and prints
 * `[BOOT] DTB found at ...`; returns NULL and prints `[BOOT] DTB not
 * found: ...` with each candidate's code otherwise. A blob larger than
 * `cap` gives FDT_ERR_TOOBIG and is not copied; a copy that fails the
 * structure check is cleared (all `cap` bytes zeroed). `out_rc`, when not
 * NULL, receives each candidate's code (n entries; an entry is written
 * only for candidates that were tried). Reads physical addresses
 * directly: call it with the MMU off or on addresses mapped one-to-one.
 */
const void *dtb_find_blob(const struct dtb_candidate *cand, int n,
                          uint64_t excl_lo, uint64_t excl_hi,
                          void *dst, uint32_t cap, int *out_rc);

#if defined(PLATFORM_QEMU_VIRT)
/*
 * QEMU virt, loaded as an ELF with -kernel, enters with x0 = 0: QEMU
 * passes a DTB only to images it treats as Linux. It still writes its
 * DTB (with fresh /chosen rng-seed and kaslr-seed on every reset) at the
 * start of RAM when the image leaves room there, and otherwise at
 * address 0, the start of the flash region (QEMU 8.2 hw/arm/boot.c,
 * arm_setup_direct_kernel_boot). SLM-OS is linked at the start of RAM,
 * so the blob is at address 0. That placement is QEMU 8.2's behaviour,
 * not a documented interface: if a later QEMU moves the blob elsewhere,
 * this returns NULL and the test kernel's
 * test_qemu_boot_blob_found_and_seeds_absorbed fails.
 *
 * Runs dtb_find_blob over both places with the kernel image excluded and
 * a 64 KB buffer in the kernel's BSS as the copy, and returns that copy
 * or NULL. The copy
 * stays readable once the MMU is on (address 0 is left unmapped so a NULL
 * dereference still faults) and lies inside the kernel image, so the PMM
 * never hands it out. Must run before the MMU is enabled. Not called on
 * a UEFI-direct boot.
 */
const void *dtb_qemu_find_boot_blob(void);
#endif

#endif /* DTB_H */
