# Device-Local File Contract

This document defines the standard writable layout under `/mnt/files`
for host tooling, runtime blob activation, and boot-managed copies.

`/mnt/files` remains the single device-local ingress root.

## Standard Paths

| Path | Purpose | Producer | Consumer |
|---|---|---|---|
| `/mnt/files/policies/` | Operator-supplied runtime blob files | `slm-put.py`, `slm-modelctl.py`, shell `put` / `xput` / `xput-bin`, shell `http get` | `eviction model load ...`, `sched model load ...` |
| `/mnt/files/models/` | General model artifacts that are not directly policy blobs | `slm-put.py`, shell `put` / `xput` / `xput-bin`, shell `http get` | `model load`, `slm load`, accelerator-specific loaders |
| `/mnt/files/autoload/` | Fallback system-managed autoload blob area when there is no boot FAT volume (everywhere but Pi 5); not persistent | `eviction model autoload set ...`, `sched model autoload set ...` | boot-time autoload replay fallback |
| `/mnt/files/help/` | Boot-generated help text | kernel `help_init()` | shell `help` |

## Contract Rules

- Host-side blob uploads should default to `/mnt/files/policies/<name>`.
- Runtime activation commands consume files; they do not invent their own
  storage location.
- Autoload does not point at arbitrary operator files after `autoload
  set`. The kernel snapshots the validated source blob into a
  system-managed canonical store and records that canonical path plus
  the managed copy's size/checksum identity in `blob_autoload.conf`.
- When boot FAT storage is available, the authoritative managed store is
  persistent and lives under `0:/slmstore/autoload/` with the config at
  `0:/slmstore/blob_autoload.conf`.
- `/mnt/files/autoload/` remains reserved as a system-managed fallback
  area. Operators should treat both it and `0:/slmstore/autoload/` as
  implementation detail, not as primary upload targets.
- `scripts/tools/slm-modelctl.py` enforces this contract for its
  managed blob flows:
  - `load`, `apply`, and `autoload-set` accept operator-managed blob
    paths only under `/mnt/files/policies/` or `/mnt/files/models/`
  - `/mnt/files/autoload/` is intentionally rejected there because it
    is reserved for kernel-managed canonical autoload copies
- Existing demo/test assets may still live elsewhere under `/mnt/files`
  for compatibility. This contract defines the standard destinations for
  new ingress and runtime-loading workflows.

## Current Boot Behavior

The kernel mounts `/mnt/files` as LittleFS. On the Pi 5 it is a file on the SD
card's boot partition
([`filesystem.md`](../filesystem.md#the-store-on-the-sd-card)); without a usable
card, and on every other platform, it is a RAM disk formatted at each boot. The
boot log says which.

It then creates these standard directories:

- `/mnt/files/policies`
- `/mnt/files/models`
- `/mnt/files/autoload`
- `/mnt/files/help`

## Persistence Semantics

Files written under `/mnt/files` are lost at reboot on every platform except
the Pi 5, so host tooling must upload them again after each boot there. On the
Pi 5 a closed file stays (checked in QEMU and on pi-5-2, #1551, #1561):

| Platform | `/mnt/files` | Managed autoload store |
|---|---|---|
| Pi 5 | `0:/slmstore/files.lfs` on the SD card, persistent | `0:/slmstore/`, persistent |
| Jetson, x86-64, QEMU | RAM, lost at reboot | `/mnt/files/autoload/`, lost at reboot |

On Jetson, GGUF models that must be present at every boot are placed on the
NVMe ESP (or the SD card) under `\slmos\models\`. They appear read-only in
`/boot/models` and are outside this contract
([`filesystem.md`](../filesystem.md#models-from-the-firmware-bootmodels)).

*Last updated: 15 December 2026*
