/*
 * boot_entropy.h - Firmware entropy handed over by the UEFI stub (#1308).
 *
 * Pi 5 firmware puts /chosen/rng-seed in its DTB, and a loader may supply
 * /chosen/kaslr-seed (kexec-tools did on the former Jetson kexec boot);
 * rng_init() folds both into the pool. A UEFI-direct boot's firmware DTB
 * carries neither, so before ExitBootServices efi_stub_entry() asks the
 * firmware's EFI_RNG_PROTOCOL for BOOT_ENTROPY_REQUEST bytes
 * (efi_rng_fetch(), efi_rng.c) and leaves them in this record. rng_init()
 * absorbs them beside the DTB seeds and wipes them; kernel_main seeds lwIP
 * from them first, as it does from the DTB seeds.
 *
 * Why a boot record and not /chosen/rng-seed in the DTB: the stub only
 * reads the firmware's DTB, and the FDT library is read-only. Adding a
 * property means growing the blob, which UEFI leaves with no guaranteed
 * slack, so the stub would have to allocate and relocate a new DTB, and
 * the relocation checks, the model loader's exclusion list and the PMM's
 * DTB reserve all track the firmware's blob. A record in .data is written
 * the same way as slmos_boot_source (boot_source.h) and needs none of that.
 *
 * The record lives in .data (non-zero initialiser): the stub writes it
 * before the image is copied to the link address and before primary_cpu
 * clears .bss. Every entry path other than the UEFI stub leaves
 * BOOT_ENTROPY_NOT_UEFI.
 *
 * Copies of the seed: rng_init() wipes the one the kernel runs with. On
 * the stub's caches-on copy path the stub wipes the loaded image's copy
 * after copying it, and every EFI_STUB_ABORT return wipes it first. On
 * the boot.S caches-off fallback the loaded image is the copy source, so
 * its copy is left in memory the PMM later hands out; user pages are
 * zeroed before EL0 sees them (elf_user.c, syscall.c).
 */
#ifndef BOOT_ENTROPY_H
#define BOOT_ENTROPY_H

#include <stddef.h>
#include <stdint.h>

/* Bytes the stub asks EFI_RNG_PROTOCOL for (Linux's EFI stub asks for 32,
 * EFI_RANDOM_SEED_SIZE), which is also the record's capacity. */
#define BOOT_ENTROPY_REQUEST  32u
#define BOOT_ENTROPY_MAX      BOOT_ENTROPY_REQUEST

enum boot_entropy_status {
    /* Not a UEFI-direct boot: the stub never ran. The initialiser. */
    BOOT_ENTROPY_NOT_UEFI = 1,
    /* UEFI-direct, and the firmware has no EFI_RNG_PROTOCOL. */
    BOOT_ENTROPY_ABSENT   = 2,
    /* UEFI-direct, the protocol is there, and GetRNG failed. */
    BOOT_ENTROPY_FAILED   = 3,
    /* UEFI-direct, `len` seed bytes in the record. */
    BOOT_ENTROPY_OK       = 4,
    /* The bytes were absorbed by rng_init() and wiped; `len` is kept for
     * the report. */
    BOOT_ENTROPY_CONSUMED = 5,
};

struct boot_entropy_record {
    uint32_t status;        /* enum boot_entropy_status */
    uint32_t len;           /* seed bytes, <= BOOT_ENTROPY_MAX */
    uint64_t efi_status;    /* LocateProtocol / GetRNG result, for the log */
    uint8_t  seed[BOOT_ENTROPY_MAX];
};

/* Defined in kernel/src/boot_entropy.c. */
extern volatile struct boot_entropy_record slmos_boot_entropy;

/*
 * Copy the record's seed into `out` (up to `cap` bytes) when it holds a
 * valid one (status OK, 0 < len <= BOOT_ENTROPY_MAX). Returns the number of
 * bytes copied, 0 otherwise. Does not change the record.
 */
size_t boot_entropy_copy(const volatile struct boot_entropy_record *rec,
                         uint8_t *out, size_t cap);

/*
 * Zero the record's seed bytes and, if it held a valid seed, mark it
 * BOOT_ENTROPY_CONSUMED. `len` is kept.
 */
void boot_entropy_wipe(volatile struct boot_entropy_record *rec);

/* Short name of the record's state for the boot log: "n/a", "absent",
 * "failed", "ok", "consumed" or "bad". */
const char *boot_entropy_status_name(uint32_t status);

#endif /* BOOT_ENTROPY_H */
