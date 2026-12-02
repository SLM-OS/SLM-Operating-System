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

/* slmos_efi_prereloc_decision: what the stub decided and why. Non-zero
 * so the variable lives in .data and survives the copy and BSS clear. */
#define SLMOS_PRERELOC_DECISION_NONE        1  /* no stub, or no copy needed */
#define SLMOS_PRERELOC_DECISION_STUB        2  /* stub copied, caches on */
#define SLMOS_PRERELOC_DECISION_FALLBACK    3  /* pre-EBS map said no */
#define SLMOS_PRERELOC_DECISION_DOWNGRADED  4  /* pre-EBS yes, final EBS map no */
#define SLMOS_PRERELOC_DECISION_VETOED      5  /* test veto (test-qemu-uefi) */

#ifndef __ASSEMBLER__
/* Non-zero (so the variables stay in .data) and pairwise distinct. */
_Static_assert(SLMOS_PRERELOCATED_NO != 0 && SLMOS_PRERELOCATED_DONE != 0 &&
               SLMOS_PRERELOCATED_NO != SLMOS_PRERELOCATED_DONE,
               "prerelocated flag values must be non-zero and distinct");
_Static_assert(SLMOS_PRERELOC_DECISION_NONE != 0 &&
               SLMOS_PRERELOC_DECISION_STUB != 0 &&
               SLMOS_PRERELOC_DECISION_FALLBACK != 0 &&
               SLMOS_PRERELOC_DECISION_DOWNGRADED != 0 &&
               SLMOS_PRERELOC_DECISION_VETOED != 0,
               "decision values must be non-zero (.data initialiser)");
_Static_assert((1u << SLMOS_PRERELOC_DECISION_NONE |
                1u << SLMOS_PRERELOC_DECISION_STUB |
                1u << SLMOS_PRERELOC_DECISION_FALLBACK |
                1u << SLMOS_PRERELOC_DECISION_DOWNGRADED |
                1u << SLMOS_PRERELOC_DECISION_VETOED) == 0x3Eu,
               "decision values must be distinct (1..5)");
#endif

#endif /* EFI_PRERELOC_H */
