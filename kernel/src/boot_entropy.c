/*
 * boot_entropy.c - The UEFI stub's firmware-entropy record (#1308).
 *
 * See boot_entropy.h. Kept free of other kernel headers so the host test
 * (host-tools/boot-entropy) compiles it unchanged.
 */

#include "boot_entropy.h"

/* .data: the non-zero status initialiser keeps the whole object out of
 * .bss, so the stub's write survives the relocation copy and the BSS
 * clear (boot_entropy.h). */
volatile struct boot_entropy_record slmos_boot_entropy = {
    .status = BOOT_ENTROPY_NOT_UEFI,
};

size_t boot_entropy_copy(const volatile struct boot_entropy_record *rec,
                         uint8_t *out, size_t cap)
{
    if (rec == NULL || out == NULL || cap == 0u) {
        return 0;
    }
    if (rec->status != BOOT_ENTROPY_OK) {
        return 0;
    }
    uint32_t len = rec->len;
    if (len == 0u || len > BOOT_ENTROPY_MAX) {
        return 0;
    }
    size_t n = len < cap ? len : cap;
    for (size_t i = 0; i < n; i++) {
        out[i] = rec->seed[i];
    }
    return n;
}

void boot_entropy_wipe(volatile struct boot_entropy_record *rec)
{
    if (rec == NULL) {
        return;
    }
    /* Volatile stores: the optimiser cannot drop them. */
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        rec->seed[i] = 0;
    }
    if (rec->status == BOOT_ENTROPY_OK) {
        rec->status = BOOT_ENTROPY_CONSUMED;
    }
}

const char *boot_entropy_status_name(uint32_t status)
{
    switch (status) {
    case BOOT_ENTROPY_NOT_UEFI: return "n/a";
    case BOOT_ENTROPY_ABSENT:   return "absent";
    case BOOT_ENTROPY_FAILED:   return "failed";
    case BOOT_ENTROPY_OK:       return "ok";
    case BOOT_ENTROPY_CONSUMED: return "consumed";
    default:                    return "bad";
    }
}
