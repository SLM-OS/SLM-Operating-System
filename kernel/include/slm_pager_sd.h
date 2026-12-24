/*
 * SD card source of the SLM weight pager (#1534, WEIGHT_PAGER=ON only).
 *
 * A model file on the boot FAT partition is looked up once, through FatFs, and
 * its place on the card is kept as a list of extents. Reads then go to the
 * block device, so FatFs, which is not reentrant, is not entered during a
 * prompt.
 */

#ifndef SLM_PAGER_SD_H
#define SLM_PAGER_SD_H

#include <stdint.h>
#include <stddef.h>

#define SLM_PAGER_SLOTS 4u /* SLM_MAX_SLOTS in runtime/src/slm/registry.rs */

/*
 * Look up `path[slot]` ("0:/dir/file.gguf", or "/dir/file.gguf") for every slot
 * that is not NULL. Each file must have the length of the model loaded in its
 * slot; `seq[slot]` gets that model's load number. Holds the boot media until
 * slm_pager_sd_close(). Returns 0, or -1 with the reason in `why` and nothing
 * held. Shell task only, under the mutation lock (FatFs).
 */
int slm_pager_sd_open(const char *const path[SLM_PAGER_SLOTS],
                      uint64_t seq[SLM_PAGER_SLOTS], char *why, size_t why_len);

/* Forget the files. No-op when none are open. The pager must be off. */
void slm_pager_sd_close(void);

/*
 * Read `len` bytes at `offset` of the file of `slot`. 0, or -1. Called by the
 * pager, one at a time (under the slm::registry lock), from task context.
 */
int32_t slm_pager_sd_read(uint32_t slot, uint64_t offset, uint8_t *dst, uint32_t len);

/* Number of extents of a slot's file (tests). */
uint32_t slm_pager_sd_extents(uint32_t slot);

#endif /* SLM_PAGER_SD_H */
