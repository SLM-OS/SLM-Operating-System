/*
 * boot_ssh_layout.h - layout of struct boot_ssh_record for assembly (#1400).
 *
 * Plain integers (no C suffixes or declarations) so boot.S can include
 * this header as well as C, like task_layout.h. boot_ssh.h pins both
 * values against the struct with _Static_assert, so a change to the
 * struct that is not made here stops the build.
 *
 * boot.S uses them to zero the file bytes of the loaded image's record
 * after its caches-off relocation copy: bytes BOOT_SSH_REC_DATA_OFF up to
 * BOOT_SSH_REC_SIZE, in 8-byte stores (both are multiples of 8).
 */
#ifndef BOOT_SSH_LAYOUT_H
#define BOOT_SSH_LAYOUT_H

/* offsetof(struct boot_ssh_record, key_data): the two file headers
 * (status, length, firmware status, verdict) come first and are kept. */
#define BOOT_SSH_REC_DATA_OFF  48
/* sizeof(struct boot_ssh_record). */
#define BOOT_SSH_REC_SIZE      2520

#endif /* BOOT_SSH_LAYOUT_H */
