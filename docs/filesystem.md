# Filesystem and VFS

How SLM-OS names and stores files: the virtual filesystem (VFS) tree, the
virtual files under `/sys` and `/proc`, the LittleFS volume at `/mnt/files`,
the firmware-delivered models at `/boot/models`, and the FAT boot partition
on Pi 5.

The per-platform matrix is in [`fact-sheets/storage.md`](fact-sheets/storage.md).
The directories that host tools may write are defined by the
[device-file contract](contracts/device-file-contract.md). The shell commands
are listed in [`shell.md`](shell.md#filesystem-commands).

---

## Overview

```
┌─────────────────────────────────────────────────────────────────┐
│  Shell commands, Lua, model loaders, SSH key store              │
├─────────────────────────────────────────────────────────────────┤
│  VFS (kernel/src/vfs.c)                                         │
│    virtual nodes:  /sys/*  /proc/*                              │
│    mount points:   /mnt/files  /boot/models                     │
├──────────────────────────────────┬──────────────────────────────┤
│  LittleFS wrapper                │  boot_models.c               │
│  (kernel/fs/littlefs_slm.c)      │  read-only view of the pages │
├──────────────────────────────────┤  the UEFI stub filled        │
│  Block device (blkdev.h)         │  (Jetson, UEFI boots)        │
├──────────────────────────────────┤                              │
│  RAM disk (ramdisk.c)            │                              │
└──────────────────────────────────┴──────────────────────────────┘

Outside the VFS (Pi 5):  FatFs volume 0: on the SD card's FAT boot
partition, used directly by the autoload store and `kernel stage`.
```

### What survives a reboot

| Location | Survives a reboot | Where |
|---|---|---|
| `/mnt/files` | **No**, on every platform (on Pi 5 by code, #1551) | RAM disk, formatted at each boot |
| `/boot/models` | Yes; read-only from SLM-OS | Jetson: `\slmos\models\*.gguf` on the NVMe ESP or the SD card |
| `0:/slmstore/` (policy autoload) | Yes | Pi 5 FAT boot partition only; not a VFS path |
| `0:/tryboot.img`, `0:/kernel_2712.img` | Yes | Pi 5 FAT boot partition only; not VFS paths |

Anything that must outlive a reboot is therefore uploaded again after each
boot ([`deploy/slm-put.md`](deploy/slm-put.md)), embedded in the image, placed
on the Jetson ESP, or, for a policy model on Pi 5, registered with
`autoload set`.

`/mnt/files` was meant to persist on Pi 5 through an image file on the boot
partition. That code is in the tree but is not reached; see
[The persistent store](#the-persistent-store-not-in-use).

---

## Directory tree

```
/
├── sys/                memory, cpus, ipc, model, uptime, version
├── proc/               tasks, self
├── components/         empty directory
├── boot/
│   └── models/         only when the UEFI stub delivered a model file
└── mnt/
    └── files/          LittleFS on the RAM disk
        ├── policies/   models/   autoload/   help/
        ├── hello.txt   readme.txt   preload.conf
        └── *.lua       demo and admin scripts
```

`vfs_init()` creates the virtual nodes. `kernel_main()` mounts `/mnt/files` and
creates its standard directories, then `help_init()` and `demo_init()` write the
help texts, the demo scripts and `preload.conf`. Builds that embed a Hailo HEF
or the sample digits write those too. All of it is rewritten at each boot.

---

## Virtual files

Each read calls a function that formats the current value, so a virtual file
has no stored size (`stat` reports 0) and is read from its start only.

| File | Content |
|---|---|
| `/sys/memory` | `total_kb`, `used_kb`, `free_kb`, `total_pages`, `free_pages` |
| `/sys/cpus` | `count`, `online` |
| `/sys/uptime` | `uptime_seconds`, `uptime_ms` |
| `/sys/version` | `name`, `version`, `build`, `commit` |
| `/sys/ipc` | `queues`, `buffers`, `msgs_sent`, `msgs_recv` |
| `/sys/model` | sections `[weight_pool]` and `[workspace_pool]`, each with `total`, `free`, `allocated` |
| `/proc/tasks` | one line per task, no header: ID, name, state, effective priority, CPU |
| `/proc/self` | the calling task: `id`, `name`, `state`, `priority`, `effective_priority`, `cpu`, `switches` |

---

## VFS

Header `kernel/include/vfs.h`, code `kernel/src/vfs.c`.

### Limits

| Constant | Value | Meaning |
|---|---|---|
| `VFS_MAX_PATH` | 128 | Longest path, NUL included |
| `VFS_MAX_NAME` | 64 | Longest node name, NUL included |
| `VFS_MAX_CHILDREN` | 16 | Entries in one virtual directory |
| `VFS_MAX_NODES` | 64 | Nodes in the static pool |

The limits on children and nodes apply to the virtual tree. Files inside a
mount are not VFS nodes.

Nodes come from a static pool and are never returned to it: `vfs_unmount()`
clears a node but does not free its slot. The pool has no lock. Nodes are created
at boot on CPU 0, before the scheduler starts.

### Calls

| Function | Purpose |
|---|---|
| `vfs_create_dir()`, `vfs_create_file()` | Add a virtual directory, or a file with a read callback |
| `vfs_lookup()` | Node for an absolute path |
| `vfs_lookup_mount()` | Node or mount for a path, plus the rest of the path inside the mount |
| `vfs_read_path()`, `vfs_list_path()`, `vfs_stat_path()` | Read, list and stat that work on virtual nodes and mounts alike |
| `vfs_mount()`, `vfs_unmount()` | Attach and detach a filesystem; `vfs_mount()` returns the node that `vfs_unmount()` takes |
| `vfs_get_mount_ctx()` | The mount's context pointer, used for writes |

A filesystem provides `struct vfs_fs_ops` with three calls: `read`, `readdir`
and `stat`. **The VFS has no write path.** A command that writes calls
`vfs_get_mount_ctx()`, gets the `struct lfs_mount *`, and calls the
`littlefs_*` functions. A mount without a context, such as `/boot/models`,
refuses with "Not a mounted filesystem".

A read callback must write at most `size` bytes and return the count, or -1. The
existing callbacks keep a `remain` count and recompute it after each
`uart_snprintf()`, so `size - pos` cannot underflow.

---

## LittleFS

[LittleFS](https://github.com/littlefs-project/littlefs) 2.9 is vendored in
`kernel/lib/littlefs/` and built without `malloc`. The wrapper is
`kernel/fs/littlefs_slm.c` (header `littlefs_slm.h`); `kernel/fs/littlefs_vfs.c`
connects it to the VFS.

| Constant | Value | Meaning |
|---|---|---|
| `LFS_SLM_CACHE_SIZE` | 4096 | Read and program buffers, bytes |
| `LFS_SLM_LOOKAHEAD_SIZE` | 1024 | Block-allocation bitmap, bytes (8192 blocks) |
| `LFS_SLM_BLOCK_CYCLES` | 500 | Erase count before metadata is moved |
| `LFS_SLM_MAX_FILES` | 4 | Open files per mount |
| `LFS_SLM_MAX_DIRS` | 4 | Open directories per mount |
| `LFS_MAX_MOUNTS` | 8 | Mounts at once (in `littlefs_slm.c`) |

- **Mounting:** `littlefs_mount_at(path, dev, format)` mounts a block device at
  a VFS path and returns the `struct lfs_mount *`, or NULL.
- **Files and directories:** `littlefs_file_open()`, `_close()`, `_read()`,
  `_write()`, `_seek()`, `_size()`, `_sync()`, `_truncate()`;
  `littlefs_dir_open()`, `_close()`, `_read()`; `littlefs_mkdir()`,
  `littlefs_remove()`, `littlefs_rename()`, `littlefs_stat_path()`;
  `littlefs_stat()` for block usage. Flags and error codes are LittleFS's own
  (`LFS_O_*`, `LFS_ERR_*` in `lfs.h`).
- **Handles** carry a generation number, so a handle kept after its file was
  closed is refused instead of reaching whichever file now uses the slot.
- **Locking:** each mount has its own IRQ-saving spinlock, taken around every
  LittleFS call. There is no lock across the whole VFS.

---

## Block devices

`struct blkdev` (`kernel/include/blkdev.h`) describes a device by its read,
program and erase sizes, a block count and four operations: `read`, `prog`,
`erase` and `sync`. The semantics are those of flash: a block is erased to 0xFF
before it is programmed. `blkdev_register()` and `blkdev_find()` manage a
registry of up to `BLKDEV_MAX_DEVICES` (8) devices.

### RAM disk

`ramdisk_create(name, block_size, block_count)` takes its memory from the page
allocator and fills it with 0xFF. `ramdisk_create_default()` uses 4096-byte
blocks and `RAMDISK_DEFAULT_MB` megabytes (`kernel/include/config.h`): 64 on
Jetson, 32 on the other platforms. This is the device under `/mnt/files`.

### SD card (Pi 5)

`kernel/drivers/sdhci.c` drives the Pi 5 SD slot, and an `sdhci-pci` card in
QEMU, which `make test` attaches. `boot_media_acquire()` and
`boot_media_release()` (`kernel/src/boot_media.c`) give shared access to that
card. The controller is created on first use and then kept for the life of the
kernel, because on Pi 5 creating it repeatedly wedges the firmware mailbox.

`boot_media_acquire()` returns NULL until `kernel_main()` calls
`boot_media_allow_creates()`, right after `scheduler_init()` (#414). It always
returns NULL on Jetson and x86-64, which have no SD driver.

[FatFs](http://elm-chan.org/fsw/ff/) R0.16 (`kernel/lib/fatfs/`) reads and
writes the card's FAT partition as volume `0:`. Two features use it, both
directly rather than through the VFS:

- **Policy autoload:** `sched model autoload set` and
  `eviction model autoload set` copy a validated blob to `0:/slmstore/autoload/`
  and record its path, size and checksum in `0:/slmstore/blob_autoload.conf`.
  `blob_boot_autoload()` replays it when the shell starts. Without a boot
  partition the copy goes to `/mnt/files/autoload/`, which is lost at reboot.
- **Kernel replacement:** `kernel stage` writes `0:/tryboot.img`
  ([`shell.md`](shell.md#kernel-replacement-pi-5)).

FatFs calls from different features are not serialized against each other
(#802).

---

## Models from the firmware (`/boot/models`)

SLM-OS has no NVMe driver. On a UEFI boot the EFI stub reads
`\slmos\models\*.gguf` through the firmware before ExitBootServices, NVMe
volumes first, into pages the kernel then reserves
([ADR 0002](adr/0002-uefi-model-delivery.md)). Code:
`kernel/arch/arm64/efi_model.c` and `kernel/src/boot_models.c`.

- At most 4 files of at most 2 GiB each, with names of at most 63 characters.
- `boot_models_reserve()` runs between `vmm_init()` and `pmm_init()`. It checks
  each file again and reserves its pages.
- `boot_models_mount()` creates `/boot/models` only when at least one file
  arrived.
- The mount is read-only.
- `slm load /boot/models/<name>.gguf` uses the pages in place, without a copy.
  `slm unload` leaves them reserved, so the model can be loaded again.

How to put a model on the board:
[`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md).

---

## The persistent store (not in use)

`kernel/drivers/persistent_lfs_store.c` implements a block device whose content
is an image file, `0:/slmstore/files.lfs`, on the FAT boot partition.
`kernel_main()` tries it first for `/mnt/files` and falls back to the RAM disk.

By the code, the fallback is always taken, on Pi 5 too (#1551). The mount runs
before `boot_media_allow_creates()`, so `boot_media_acquire()` still returns
NULL, `persistent_lfs_store_create()` returns NULL, and nothing tries again
later. The order has been this way since 26 April 2026. The pi-5-2 boot log of
8 December 2026 shows the RAM disk
([`suite-boot-2026-12-08.txt`](evidence/pi5-2-armstub/suite-boot-2026-12-08.txt)).

One record disagrees: [`ssh.md`](ssh.md#hardware-validation) reports a Pi 5 SSH
host key that survived a tryboot reboot in May 2026. The difference is not
explained, and persistence across a reboot has not been retested on a board.

The driver is covered by `test_littlefs.c`. In outline:

- The whole image is held in RAM, `PERSISTENT_LFS_DEFAULT_BYTES` (8 MB) when
  new.
- The first sync writes a full image to a temporary file and renames it into
  place, keeping the old one as a backup. Later syncs write one delta file
  covering the changed block range.
- Loading tries the image, then its backup, then applies the delta.

---

## Boot order

From `kernel/src/main.c`:

1. `boot_models_reserve()`, before the page allocator starts.
2. `vfs_init()`, `blkdev_init()`, `littlefs_init()`.
3. `/mnt/files` is mounted and its directories and files are written.
4. `scheduler_init()`, then `boot_media_allow_creates()`.
5. In the shell task, `shell_init()` runs the `preload.conf` models and the
   policy autoload.

The log line for step 3 says "(1 MB RAM fallback)". The text is out of date: the
size is `RAMDISK_DEFAULT_MB`, as the LittleFS mount line above it shows.

---

## Adding a storage device

1. Implement `struct blkdev_ops` and fill in a `struct blkdev`.
2. Call `blkdev_register()`.
3. Call `littlefs_mount_at(path, dev, false)`. Pass `true` only to erase and
   format the device.

A filesystem other than LittleFS implements `struct vfs_fs_ops` and calls
`vfs_mount()`.

---

## Tests

`make test` runs them all ([`testing.md`](testing.md)).

| File in `kernel/tests/` | Covers |
|---|---|
| `test_vfs.c` | Virtual tree, lookup, virtual file contents |
| `test_littlefs.c` | RAM disk, LittleFS wrapper, stale handles, VFS mounts, persistent store |
| `test_fat32.c`, `test_sdhci.c`, `test_boot_media.c` | FatFs, the SD driver, the boot-media gate and reference count |
| `test_boot_models.c` | Firmware-delivered models |
| `test_blob_autoload.c` | Policy autoload store |

`make test-qemu-uefi` also checks model delivery through real UEFI firmware in
QEMU.

---

*Last updated: 15 December 2026*
