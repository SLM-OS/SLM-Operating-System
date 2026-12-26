/*
 * kernel_cmd.h — `kernel` admin shell command surface.
 *
 * Stage 4 of the dynamic-kernel-replace plan (#370). Wires the
 * Stage 1 / 2 / 3 building blocks (BCM mailbox tag helpers, FatFs,
 * SDHCI driver) into a top-level `kernel` shell command with
 * subcommands:
 *
 *   kernel status
 *     Show the running kernel's identity (SLMOS_VERSION /
 *     SLMOS_BUILD_STAMP / SLMOS_BUILD_SHA from build_info.h) and
 *     whether a tryboot candidate is staged on the SD card.
 *
 *   kernel stage <vfs-path>
 *     Copy the VFS file at <vfs-path> to the SD card's FAT32
 *     partition 1 as `tryboot.img`, plus a `tryboot.sha` sidecar
 *     containing the SHA-256 of the staged bytes.
 *
 *   kernel activate [force]
 *     Arm the firmware tryboot flag via the BCM mailbox (Stage 1
 *     helpers), then trigger a system reset. Does not return on real
 *     hardware. Refuses, with nothing armed, unless the card has a
 *     `tryboot.txt` that selects `tryboot.img`, the armstub it names,
 *     no `autoboot.txt`, and a `tryboot.img` that matches
 *     `tryboot.sha` (#1572). `force` skips only the save of /mnt/files.
 *
 *   kernel promote
 *     Make the candidate the default kernel. Refuses unless
 *     `tryboot.img` matches `tryboot.sha`. `kernel_2712.img` is
 *     switched to the staged image by one block write, so a power cut
 *     at any point leaves a whole old or new kernel (#1552). Then
 *     removes the staged names and frees the old kernel.
 *
 *   kernel rollback
 *     Delete `tryboot.img` and `tryboot.sha`. Clears the firmware
 *     tryboot flag in case it was armed.
 *
 * State machine (inferred from FAT file existence):
 *   empty          : no `tryboot.img`
 *   staged         : `tryboot.img` + `tryboot.sha` exist
 *   armed          : same on-disk state as `staged`; the firmware
 *                    tryboot flag is set but not visible to us
 *                    (one-shot, consumed by next boot)
 *   promoted       : kernel_2712.img has been replaced by the
 *                    former tryboot.img; tryboot.img is gone
 *   rolled_back    : same as `empty`
 *
 * Concurrency: the command is registered with `mutates = true` so
 * the shell dispatcher serializes concurrent admin sessions. Other
 * users of the boot partition wait for the command's session on it
 * (boot_fat.h, #802).
 *
 * Block backend: probes via `sdhci_create_qemu_pci()` on QEMU virt
 * (test path) and `sdhci_create_bcm2712()` on Pi 5 (production
 * path). Mounts on each command, unmounts before returning. After a
 * power cut during promote, `tryboot.img` or the temporary
 * `kernel_2712.old` can name the active kernel's clusters; stage,
 * promote and rollback clear that first, without freeing the clusters.
 */

#ifndef KERNEL_CMD_H
#define KERNEL_CMD_H

#include <stdint.h>

/* The firmware calls that `kernel activate` ends with. The first two return
 * 0 on success. */
struct tryboot_firmware {
    int  (*set_reboot_flags)(uint32_t flags);
    int  (*notify_reboot)(void);
    void (*reset)(void);
};

#if defined(ENABLE_BOOT_TESTS)
/* While set, used instead of the board's firmware. */
extern const struct tryboot_firmware *volatile kernel_tryboot_firmware_for_test;
#endif

/*
 * Register the `kernel` shell command. Must be called once during
 * shell init, before the shell task starts dispatching.
 */
void kernel_cmd_register_shell(void);

#endif /* KERNEL_CMD_H */
