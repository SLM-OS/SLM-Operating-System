# Storage / Filesystem — Fact Sheet

Block devices, VFS, filesystem backends. Narrative: [`filesystem.md`](../filesystem.md).

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| `/mnt/files` (workspace) | LittleFS on RAM disk, 32 MB | Same, 32 MB | Same, 64 MB | Same, 32 MB |
| `/mnt/files` survives a reboot | ❌ | ❌ 0 of 6 test files survived on pi-5-2 ([2026-12-16](../evidence/pi5-files-persistence-1551/README.md), #1551) | ❌ | ❌ |
| Persistent storage | ❌ | ✅ FAT boot partition on the SD card: policy autoload store, staged kernel | ❌ for writes; 🟡 read-only model files through UEFI | ❌ |
| Models delivered by the firmware (`/boot/models`, ADR 0002) | UEFI boots only (`make test-qemu-uefi`) | — | ✅ `\slmos\models\*.gguf`, NVMe volumes first | — |
| Block device drivers | `ramdisk.c`; `sdhci.c` on an `sdhci-pci` card (tests) | `ramdisk.c`; `sdhci.c` (BCM2712 SD slot) | `ramdisk.c` | `ramdisk.c` |
| Filesystems used | LittleFS; FatFs (tests) | LittleFS; FatFs on the boot partition | LittleFS | LittleFS |
| LittleFS version | 2.9 (`kernel/lib/littlefs/`) | Same | Same | Same |
| FatFs version | R0.16 (`kernel/lib/fatfs/`) | Same | not used | not used |
| Boot FAT store | — | `0:/slmstore/`: autoload blobs and `blob_autoload.conf`; `0:/tryboot.img`: staged kernel | — | — |
| Boot-media gate | `boot_media_acquire/release` refcount; opens after `scheduler_init()` (#414) | Same | `boot_media_acquire()` returns NULL | Same as Jetson |
| VFS mounts | LittleFS | LittleFS | LittleFS, `/boot/models` | LittleFS |
| VFS operations | read, list, stat; writes go to the mount's LittleFS calls | Same | Same | Same |
| Max path length | `VFS_MAX_PATH` (128) | Same | Same | Same |
| Shell file commands | `ls cd pwd cat write append mkdir rm mv cp touch stat tree wc hexdump grep find df truncate put xput xput-bin xget-bin` | Same | Same | Same |
| File handle generation counter | ✅ (prevents stale-handle reuse) | ✅ | ✅ | ✅ |
| Locking | One spinlock per LittleFS mount; no VFS-wide lock | Same | Same | Same |
| Model files from the VFS | ONNX `model load <path>`, GGUF `slm load <path>` | Same | Same; GGUF from `/boot/models` without a copy | Same |
| Embedded assets | Lua scripts, ONNX models, AI policy weights in the image | Same | Same | Same |

## Skipped / Blocked

- **Persistent `/mnt/files`** — on Pi 5, `persistent_lfs_store_create()` runs before the boot-media gate opens, so the RAM disk is always mounted (#1551, [details](../filesystem.md#the-persistent-store-not-in-use)). The other platforms have no writable storage device. This also loses the SSH host key and users (Jetson #1400, Pi 5 #1551).
- **Storage drivers on the other platforms** — no NVMe, SATA or eMMC driver on Jetson or x86-64.
- **FatFs sharing** — calls from different features on volume `0:` are not serialized (#802).
- **Explicit transactions** — LittleFS has its own power-loss safety; nothing is exposed to the shell.
- **File permissions / ownership** — none: no file owners, modes or ACLs.

## See also

- [`filesystem.md`](../filesystem.md) (VFS, LittleFS, boot media)
- [`contracts/device-file-contract.md`](../contracts/device-file-contract.md) (writable layout under `/mnt/files`)
- [`adr/0002-uefi-model-delivery.md`](../adr/0002-uefi-model-delivery.md) (model delivery)
- [`archive/plans/dynamic-kernel-replace-plan.md`](../archive/plans/dynamic-kernel-replace-plan.md) (original boot-media and kernel staging plan)
- `kernel/drivers/ramdisk.c`, `kernel/drivers/sdhci.c`, `kernel/src/boot_media.c`, `kernel/src/boot_models.c`

*Last updated: 15 December 2026*
