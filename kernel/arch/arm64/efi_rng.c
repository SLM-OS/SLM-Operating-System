/*
 * efi_rng.c - Boot entropy from EFI_RNG_PROTOCOL (#1308).
 *
 * Called by efi_stub_entry() before ExitBootServices. The firmware DTB a
 * UEFI-direct boot receives has no /chosen/rng-seed or kaslr-seed (a kexec
 * boot gets an 8-byte kaslr-seed from kexec-tools), so the seed comes from
 * the firmware's RNG protocol when it offers one; boot_entropy.h says why
 * it goes in a boot record and not in the DTB.
 *
 * Takes the boot services table explicitly so the kernel and host tests
 * can drive it with a fake one. No kernel headers beyond efi.h and
 * boot_entropy.h, for the host test.
 */

#include "efi.h"
#include "boot_entropy.h"

uint32_t efi_rng_fetch(efi_boot_services_t *bs,
                       volatile struct boot_entropy_record *rec)
{
    if (rec == NULL) {
        return BOOT_ENTROPY_ABSENT;
    }
    for (size_t i = 0; i < BOOT_ENTROPY_MAX; i++) {
        rec->seed[i] = 0;
    }
    rec->len = 0;
    rec->efi_status = EFI_NOT_FOUND;
    rec->status = BOOT_ENTROPY_ABSENT;

    if (bs == NULL || bs->locate_protocol == NULL) {
        return rec->status;
    }

    efi_guid_t guid = EFI_RNG_PROTOCOL_GUID;
    efi_rng_protocol_t *rng = NULL;
    efi_status_t st = bs->locate_protocol(&guid, NULL, (void **)&rng);
    rec->efi_status = st;
    if (st != EFI_SUCCESS || rng == NULL || rng->get_rng == NULL) {
        return rec->status;
    }

    /* The buffer is one larger than asked for, with a guard byte, so a
     * firmware that writes past value_length is caught instead of
     * trusted. */
    uint8_t buf[BOOT_ENTROPY_REQUEST + 1];
    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = 0;
    }
    buf[BOOT_ENTROPY_REQUEST] = 0xA5;
    st = rng->get_rng(rng, NULL, BOOT_ENTROPY_REQUEST, buf);
    rec->efi_status = st;
    if (st == EFI_SUCCESS && buf[BOOT_ENTROPY_REQUEST] == 0xA5) {
        for (size_t i = 0; i < BOOT_ENTROPY_REQUEST; i++) {
            rec->seed[i] = buf[i];
        }
        rec->len = BOOT_ENTROPY_REQUEST;
        rec->status = BOOT_ENTROPY_OK;
    } else {
        if (st == EFI_SUCCESS) {
            /* Overran the buffer: report it as a device error. */
            rec->efi_status = EFI_DEVICE_ERROR;
        }
        rec->status = BOOT_ENTROPY_FAILED;
    }

    /* The local copy must not stay on UEFI's stack. */
    volatile uint8_t *vbuf = buf;
    for (size_t i = 0; i < sizeof(buf); i++) {
        vbuf[i] = 0;
    }
    return rec->status;
}
