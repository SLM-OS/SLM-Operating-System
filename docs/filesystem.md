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
│  RAM disk (ramdisk.c), or on     │                              │
│  Pi 5 the store on the SD card   │                              │
│  (persistent_lfs_store.c)        │                              │
└──────────────────────────────────┴──────────────────────────────┘

Outside the VFS (Pi 5):  FatFs volume 0: on the SD card's FAT boot
partition, used directly by the autoload store and `kernel stage`, and
at boot to find or create the store's file.
```

### What survives a reboot

| Location | Survives a reboot | Where |
|---|---|---|
| `/mnt/files` on Pi 5 | Yes, checked on pi-5-2 (2026-12-16): intact in 3 of 3 runs of write, `sync`, `shutdown`, power off and on (#1561), and over reboots and power cuts ([#1551](fact-sheets/storage.md)). Also checked in QEMU with an SD card | `0:/slmstore/files.lfs`, see [The store on the SD card](#the-store-on-the-sd-card) |
| `/mnt/files` elsewhere | **No** | RAM disk, formatted at each boot |
| `/boot/models` | Yes; read-only from SLM-OS | Jetson: `\slmos\models\*.gguf` on the NVMe ESP or the SD card |
| `0:/slmstore/` (policy autoload) | Yes | Pi 5 FAT boot partition only; not a VFS path |
| `0:/tryboot.img`, `0:/kernel_2712.img` | Yes | Pi 5 FAT boot partition only; not VFS paths |

On the other platforms, anything that must outlive a reboot is therefore
uploaded again after each boot ([`deploy/slm-put.md`](deploy/slm-put.md)),
embedded in the image, or placed on the Jetson ESP.

The boot log says which one `/mnt/files` is:

```
[INFO]   /mnt/files is on the SD card (0:/slmstore/files.lfs, 32 MB)
[WARN] /mnt/files is a RAM disk (64 MB): its files are lost at power-off
```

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
    └── files/          LittleFS on the SD card (Pi 5) or the RAM disk
        ├── policies/   models/   autoload/   help/
        ├── hello.txt   readme.txt   preload.conf
        └── *.lua       demo and admin scripts
```

`vfs_init()` creates the virtual nodes. `files_init()`
(`kernel/fs/files_mount.c`) mounts `/mnt/files` and creates its standard
directories, then `help_init()` and `demo_init()` write the help texts and the
demo scripts. Builds that embed a Hailo HEF or the sample digits write those
too. These files belong to the boot: one that differs from the image's copy is
written again, one that matches is only read. `hello.txt` and `readme.txt` are
written to a new filesystem only, and `preload.conf` only when it is missing.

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

One local change to `lfs.c` (marked `SLM-OS patch`): `lfs_bd_read` drops its
read cache when a card read fails (#1609). The cache was labelled with the
block before the read, so after one failed read the range read back as the
buffer's old bytes once the card worked again: metadata then failed its CRC
(`LFS_ERR_CORRUPT`) and file data came back wrong.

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
- **Rename** of a directory into itself (`mv d d/sub/x`), however the two paths
  are spelled, is refused with `LFS_ERR_INVAL` and changes nothing (#1690):
  LittleFS does not check for it and would lose the directory. A rename onto
  itself does nothing and succeeds, as long as the new path does not end in `/`
  or `/.`: with that ending a directory gives `LFS_ERR_NOENT`, and a file gets
  the ending as part of its name (#1752). The shell removes such endings before the call.
- **Handles** carry a generation number, so a handle kept after its file was
  closed is refused instead of reaching whichever file now uses the slot.
- **Locking:** each mount has its own sleeping lock (`kernel/include/fs_lock.h`,
  a `pi_mutex`), held around every LittleFS call with its card I/O. A task that
  waits for it sleeps. `kill` refuses a task that is inside a file operation and
  works on one that waits for its turn. The calls need a task that may sleep: not
  an interrupt handler, not under a spinlock, not an lwIP callback. At boot,
  before the scheduler runs, the lock is skipped.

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
Jetson, 32 on the other platforms. This is the device under `/mnt/files` when
there is no SD card store.

### SD card (Pi 5)

`kernel/drivers/sdhci.c` drives the Pi 5 SD slot, and an `sdhci-pci` card in
QEMU, which `make test` attaches. `boot_media_acquire()` and
`boot_media_release()` (`kernel/src/boot_media.c`) give shared access to that
card. The controller is created on first use and then kept for the life of the
kernel, because each creation costs a 50 ms settle delay, a firmware mailbox
call and a card probe. The mailbox call turns the controller's clock on. If the
firmware does not answer it within 1 s, the card is not there for that caller
(`/mnt/files` is then a RAM disk for the boot), and the next
`boot_media_acquire()` tries again (#1280). A reply slower than 100 ms prints
`mailbox: slow reply to tag 0x00038001, N ms`.

The time lost to a silent firmware has a cap only if the replies never come:
each such request keeps one of 8 buffers, and once all 8 are used (about 8 s of
waiting in total) further calls fail at once. There is no cap if every reply
comes but takes over 1 s, or if the mailbox accepts no request at all (send side
FULL): every call then waits 1 s, and each retry of the card bring-up is such a
call. Every failed try prints two error lines, also when no buffer is left.

`boot_media_acquire()` returns NULL until `kernel_main()` calls
`boot_media_allow_creates()`, right after `scheduler_init()` (#414). It always
returns NULL on Jetson and x86-64, which have no SD driver.

[FatFs](http://elm-chan.org/fsw/ff/) R0.16 (`kernel/lib/fatfs/`) reads and
writes the card's FAT partition as volume `0:`. Two features use it directly
rather than through the VFS, and the store below uses it at boot only:

- **Policy autoload:** `sched model autoload set` and
  `eviction model autoload set` copy a validated blob to `0:/slmstore/autoload/`
  and record its path, size and checksum in `0:/slmstore/blob_autoload.conf`.
  `blob_boot_autoload()` replays it when the shell starts. Without a boot
  partition the copy goes to `/mnt/files/autoload/`, which is lost at reboot.
  A config or blob that cannot be read is kept apart from one that is missing
  (#1582): `set` and `clear` then report that the saved settings could not be
  read and leave the config as it is, and `status` says so instead of `(none)`.
  If the blob of another policy stays unreadable, the `[WARN] blob_autoload:`
  line names it, and `clear` of that policy removes its entry. An entry whose
  blob is gone or has another checksum is dropped at the next `set` or `clear`.
  While the config itself, its directory sector or the marker file
  `/mnt/files/autoload/.fat-authoritative` stays unreadable, `set`, `clear` and
  `status` are refused for every policy. The shell has no way out of that: the
  config has to be replaced on the card with the board off.
- **Kernel replacement:** `kernel stage` writes `0:/tryboot.img`
  ([`shell.md`](shell.md#kernel-replacement-pi-5)).

FatFs has one volume, one attached card and no lock of its own. A user therefore
works inside a session (`kernel/fs/boot_fat.c`, header `boot_fat.h`, #802):
`boot_fat_session_begin()` waits until the volume is free, takes the card,
attaches it and mounts the volume, and `boot_fat_session_end()` undoes all of
it. The volume is free, or held by the task that began the session.

- The lock is a sleeping one with the rules of the LittleFS lock above: a caller
  must be able to sleep, `kill` refuses a holder and works on a waiting task,
  and the boot code before the scheduler runs skips it.
- A second begin by the holder, and an end by anyone else, print an `[ERROR]`
  line and change nothing.
- Lock order: shell mutation lock, session, then the locks of LittleFS and of
  the store. A holder may use `/mnt/files`; code under one of those two locks
  must not begin a session.
- `make check-boot-fat` refuses an attach or a mount anywhere else in the
  kernel.

The sessions are used by the features above, the store at boot, blob files given
as `0:/...` paths, the Hailo replay file and the weight pager's `sd` source.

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

## The store on the SD card

`kernel/drivers/persistent_lfs_store.c` is a block device whose content is one
file, `0:/slmstore/files.lfs`, on the SD card's FAT boot partition.
`files_store_mount()` (`kernel/fs/files_mount.c`) mounts it on `/mnt/files`.
Only the Pi 5 has an SD card driver (QEMU too, with an `sdhci-pci` card). A
boot-test kernel keeps the RAM disk.

### Writing

- The file is created once, 32 MB, when the card has none. After that the store
  writes changed 512-byte sectors straight to the file's own clusters. It does
  not open the FAT volume again, so it does not write the allocation table and
  the directories that the firmware needs to find the kernel.
- The policy autoload files in `0:/slmstore/` are separate. The boot only reads
  them; `sched model autoload set` and `eviction model autoload set` write them
  through FatFs.
- At boot the file's cluster chain is read and checked. It must have exactly the
  clusters the size needs, each inside the volume. Every write looks its sector
  up in that map, so none can land outside the file, also when the file is in
  pieces.
- Blocks are read from the card on first use and kept in RAM. The store takes
  its full size in RAM.
- A closed file is on the card: closing syncs, and the sync returns only after
  the card reports that it has finished programming (CMD13). LittleFS writes
  data before the metadata that points to it, with a sync between, so a power
  cut leaves the state before or after the last change. A file that is still
  open can lose what was written since its last sync: `sync`, `shutdown`,
  `reboot` and `kernel activate` save open files too
  ([`shell.md`](shell.md#sync-shutdown-and-reboot)).
- If the card refuses a write, the close fails, and later changes fail too until
  the card has taken the pending sectors. The console says when that starts and
  when it ends.
- Interrupts stay on during file operations
  ([next section](#time-with-interrupts-off)).

### Time with interrupts off

The card driver (`kernel/drivers/sdhci.c`) runs a command in short steps. It
turns interrupts off for one step at a time; the longest step copies one
512-byte block to or from the controller. It waits for the card with interrupts
on. A card that stores data can be busy for a long time: up to 58 ms at a stretch
on pi-5-2 while a 7.9 MB file was copied. Nobody else can use the controller
during a command. A task that wants the card or the file system meanwhile
sleeps, and its CPU runs other tasks (#1594).

A caller that has interrupts off itself cannot sleep. It does the steps of the
command under way and then its own, with its own interrupts off throughout. That
rule is there so that such a caller cannot hang; operations on `/mnt/files` do not
arrive that way.

Each wait for the card ends after 500 ms at the latest, and the command fails.
With the recovery after a failed transfer (a reset of the lines, then CMD12) a
card that stops answering costs one command about 1 s, and the store tries a
write three times before it gives up.

What can still take long, for the caller and for other users of the files:

- **The first search for a free block after a boot.** It walks everything stored
  and reads one 512-byte sector for about every second block in use, so its time
  follows the amount of data stored, not the size of the write. The first
  `mkdir`, the first file of more than 512 bytes or the first `df` pays for it. A
  smaller file can need a new block too, for its directory entry. Later searches
  in the same boot find those sectors in RAM. LittleFS's lookahead buffer covers
  all 8192 blocks of the store, so one walk is enough. Reading ahead after the
  boot is a possible addition (#1595).
- **Closing a large new file.** Written data stays in RAM until the close, and
  the close writes all of it to the card as one operation. Its time follows the
  size of the file, and every other user of `/mnt/files` waits until it ends. A
  file that fills the 32 MB store takes about four times as long as the one in
  the table.

Measured on pi-5-2 (2026-12-16 and 17, profiling build `4d5717f5`):

| | Copy of a 7.9 MB file | First 600-byte write after a boot, 24 MB stored |
|---|---|---|
| Longest time with interrupts off | 18 µs | 26 µs |
| Timer ticks lost, on any CPU | 0 | 0 |
| Longest operation | 5.94 s for the first copy after a boot, 2.7 to 2.8 s later | 1.14 to 1.18 s (the write itself) |
| Longest card command (up to 64 KB) | 134 ms | |
| Longest wait for a busy card | 58 ms | |

Before #1594 a whole operation ran with interrupts off: 4.6 s on pi-5-2 for the
first 600-byte write after a boot with 24 MB stored, with 462 timer ticks lost
and serial input garbled.

`df /mnt/files` prints these figures:

- the longest operation since the mount, the walk of `df` itself included. To
  measure another operation, run it first after a boot and `df` after it: the
  figure is then the longer of the two;
- the longest single card command since the store was opened. It includes the
  time other tasks ran meanwhile;
- for the card driver since the boot: the longest wait for the card in one step
  of a command, and the longest time with interrupts off.

A RAM disk has only the first one.

Before the scheduler runs, the boot itself uses the card too: mounting, writing a
new store at the first boot, and updating the built-in files after a kernel
update. This comes before the shell prompt and is not in the longest
operation.

### First boot

The file is built as `files.new` and gets its real name in one directory-sector
write, after its content is on the card. A power cut before that leaves a
`files.new`, which the next boot deletes. A card without 32 MB of free space
gets no store.

### When the store cannot be used

| Found at boot | What happens |
|---|---|
| No SD card, or no FAT partition | RAM disk |
| The card fails a read | RAM disk and a `[WARN]` line. The store is not touched; the next boot tries again |
| Card full, so no store can be created | RAM disk and a `[WARN]` line |
| `files.lfs` is damaged: wrong size, broken chain, or LittleFS cannot mount it | It is renamed to `files1.bad` and a new, empty store is started, with `[ERROR]` lines. Nothing is deleted |
| Damaged, and `files1.bad` to `files4.bad` all exist | The damaged file stays in place; RAM disk and `[ERROR]` lines. Moving the `.bad` files off the card makes room |

A store counts as damaged only when two complete reads from the card both find
it so and the card reported no error. What is not detected: changed bytes inside
a file (LittleFS has checksums for its metadata only), and a FAT whose chains
for two files share clusters.

### Stores of older builds

Builds of April 2026 wrote `files.lfs` (8 MB) with later changes in
`files.lfs.delta`. Such a store is opened once with its delta, the delta is
written into the image, and the delta files are deleted. If one of them cannot be
looked at or deleted, the store is not used in that boot, because a delta left
behind would be merged over newer files later. A power cut during a rename in
those builds could leave two names for one cluster chain. Then only the extra
directory entry is removed; the clusters and the store stay. The store keeps its
8 MB. For a 32 MB one, its files are copied off, `files.lfs` is deleted from
the card, and the next boot creates a new store.

---

## Boot order

From `kernel/src/main.c`:

1. `boot_models_reserve()`, before the page allocator starts.
2. `vfs_init()`, `blkdev_init()`, `littlefs_init()`.
3. `scheduler_init()`, then `boot_media_allow_creates()`.
4. `files_init()`: `/mnt/files` is mounted and its directories and files are
   written.
5. In the shell task, `shell_init()` runs the `preload.conf` models and the
   policy autoload.

Step 4 has to come after step 3: until then no SD card can be opened. Up to
December 2026 the mount ran before `scheduler_init()`, never saw the card and
always took the RAM disk (#1551,
[evidence](evidence/pi5-files-persistence-1551/README.md)).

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
| `test_littlefs.c` | RAM disk, LittleFS wrapper, stale handles, VFS mounts |
| `test_files_store.c` | The SD card store: power cuts, damage, card errors, full card, old format, interrupts on during card I/O, waiting and killed tasks |
| `test_fs_write_errors.c` | A refused card write at every point of `write`, `put`, `append`, `cp`, `touch`, `truncate`, `xput`, `xput-bin` and the SSH key and user saves: the command fails (#1579). A failed card read at every point of `cp`, `passwd` and the host-key load: an error, never a short copy, a user list cut down to one user or a new host key; a power cut after each card write of `passwd`; a kill and a second change while `passwd` writes (#1609). `xput-bin` over an existing file of any size: the new contents or the old file, a resume only with a matching checksum, a disk without room for both (#1706). Two sessions in `write`, `append`, `put` or `xput` at once: each file holds its own session's data (#1703) |
| `test_fat32.c`, `test_sdhci.c`, `test_boot_media.c` | FatFs, the SD driver, the boot-media gate and reference count |
| `test_boot_fat.c` | Sessions on the FAT volume (#802): a second user waits and both read the right data, a failed begin, nested and unowned use, a kill of the holder and of a waiting task |
| `test_sdhci_busy.c` | The SD driver with a controller in software: a busy card, a second user during that time, errors at its end, callers with interrupts off |
| `test_boot_models.c` | Firmware-delivered models |
| `test_blob_autoload.c` | Policy autoload store |

`make test-files-persist`, the last step of the ARM64 `make test`, boots a
production kernel twice with one SD card image and reads in the second boot what
the first one wrote. It also checks that the kernel image and `config.txt` are
unchanged and that `slmstore/files.lfs` is the only new file on the card.

`make test-qemu-uefi` also checks model delivery through real UEFI firmware in
QEMU.

---

*Last updated: 25 December 2026*
