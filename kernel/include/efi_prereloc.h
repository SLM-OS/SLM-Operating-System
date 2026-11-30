/*
 * efi_prereloc.h - values of slmos_efi_prerelocated (#25).
 *
 * Plain integers (no C suffixes or declarations) so boot.S can include
 * this header as well as C. See boot_source.h for the variable and
 * efi_stub.c (efi_prereloc_allowed, efi_prerelocate) for the path.
 */
#ifndef EFI_PRERELOC_H
#define EFI_PRERELOC_H

/* boot.S copies the image and clears the BSS with the MMU off (every
 * path other than the UEFI stub's fast path). */
#define SLMOS_PRERELOCATED_NO   1
/* efi_stub_entry copied the image and zeroed the BSS with UEFI's caches
 * on; boot.S skips both loops. */
#define SLMOS_PRERELOCATED_DONE 2

#endif /* EFI_PRERELOC_H */
