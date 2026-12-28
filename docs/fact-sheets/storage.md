# Storage / Filesystem — Fact Sheet

Block devices, VFS, filesystem backends. Narrative: [`filesystem.md`](../filesystem.md).

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| `/mnt/files` (workspace) | LittleFS on RAM disk, 32 MB (on the SD card with an `sdhci-pci` card) | LittleFS on the SD card, `0:/slmstore/files.lfs`, 32 MB; RAM disk if the card is unusable | LittleFS on RAM disk, 64 MB | Same, 32 MB |
| `/mnt/files` survives a reboot | ✅ with an SD card (`make test-files-persist`) | ✅ checked on pi-5-2, 2026-12-16 (image 5c945356): 12 of 12 boots reached the shell, and each boot after the first mounted the same store with the earlier files intact. Before the change 0 of 6 test files survived on pi-5-2 ([2026-12-16](../evidence/pi5-files-persistence-1551/README.md), #1551) | ❌ | ❌ |
| Persistent storage | ❌ | ✅ FAT boot partition on the SD card: `/mnt/files`, policy autoload store, staged kernel | ❌ for writes; 🟡 read-only model files through UEFI | ❌ |
| Models delivered by the firmware (`/boot/models`, ADR 0002) | UEFI boots only (`make test-qemu-uefi`) | — | ✅ `\slmos\models\*.gguf`, NVMe volumes first | — |
| Block device drivers | `ramdisk.c`; `sdhci.c` on an `sdhci-pci` card (tests) | `ramdisk.c`; `sdhci.c` (BCM2712 SD slot) | `ramdisk.c` | `ramdisk.c` |
| Filesystems used | LittleFS; FatFs (tests) | LittleFS; FatFs on the boot partition | LittleFS | LittleFS |
| LittleFS version | 2.9 (`kernel/lib/littlefs/`) | Same | Same | Same |
| FatFs version | R0.16 (`kernel/lib/fatfs/`) | Same | not used | not used |
| Boot FAT store | — | `0:/slmstore/`: `files.lfs` (`/mnt/files`), autoload blobs and `blob_autoload.conf`; `0:/tryboot.img`: staged kernel | — | — |
| Boot-media gate | `boot_media_acquire/release` refcount; opens after `scheduler_init()` (#414) | Same | `boot_media_acquire()` returns NULL | Same as Jetson |
| VFS mounts | LittleFS | LittleFS | LittleFS, `/boot/models` | LittleFS |
| VFS operations | read, list, stat; writes go to the mount's LittleFS calls | Same | Same | Same |
| Max path length | `VFS_MAX_PATH` (128) | Same | Same | Same |
| Shell file commands | `ls cd pwd cat write append mkdir rm mv cp touch stat tree wc hexdump grep find df truncate put xput xput-bin xget-bin` | Same | Same | Same |
| File handle generation counter | ✅ (prevents stale-handle reuse) | ✅ | ✅ | ✅ |
| Locking | One sleeping lock per LittleFS mount (`kernel/include/fs_lock.h`, a `pi_mutex`), held for the whole operation, card I/O included, with interrupts on; waiting tasks sleep (#1596). No VFS-wide lock | Same | Same | Same |
| FAT volume sharing | One user at a time: a session with a sleeping lock (`kernel/fs/boot_fat.c`, #802); used in tests | Same, for the boot partition | not used | not used |
| Model files from the VFS | ONNX `model load <path>`, GGUF `slm load <path>` | Same | Same; GGUF from `/boot/models` without a copy | Same |
| Embedded assets | Lua scripts, ONNX models, AI policy weights in the image | Same | Same | Same |

## Skipped / Blocked

- **Persistent `/mnt/files` off the Pi 5** — the other platforms have no writable storage device. On the Jetson the SSH host key and user file are read at boot from the NVMe ESP instead (#1400, [`ssh.md`](../ssh.md#the-host-key-and-users-on-a-jetson)); changes made at run time are lost at reboot.
- **Encryption** — the Pi 5 store is plain LittleFS on a FAT partition, SSH host key and password hashes included ([`security.md`](../security.md#what-is-not-protected)).
- **Storage drivers on the other platforms** — no NVMe, SATA or eMMC driver on Jetson or x86-64.
- **Explicit transactions** — LittleFS has its own power-loss safety; nothing is exposed to the shell.
- **File permissions / ownership** — none: no file owners, modes or ACLs.

## See also

- [`filesystem.md`](../filesystem.md) (VFS, LittleFS, boot media)
- [`contracts/device-file-contract.md`](../contracts/device-file-contract.md) (writable layout under `/mnt/files`)
- [`adr/0002-uefi-model-delivery.md`](../adr/0002-uefi-model-delivery.md) (model delivery)
- [`archive/plans/dynamic-kernel-replace-plan.md`](../archive/plans/dynamic-kernel-replace-plan.md) (original boot-media and kernel staging plan)
- `kernel/drivers/ramdisk.c`, `kernel/drivers/sdhci.c`, `kernel/src/boot_media.c`, `kernel/fs/boot_fat.c`, `kernel/src/boot_models.c`

*Last updated: 25 December 2026*
