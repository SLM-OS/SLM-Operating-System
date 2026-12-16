# Pi 5 `/mnt/files` persistence check (#1551)

**Result: nothing written to `/mnt/files` survives a reboot or a power cut on
the Pi 5.** 0 of 6 files were read back. `/mnt/files` is a RAM disk, formatted
at each boot.

- Board: pi-5-2, 2026-12-16 02:13 to 02:25 UTC.
- Image: clean `make kernel PLATFORM=RASPI5` of `main` at d1ed0578, sha256
  `d442952917b3bdf64af9b6eaa5e5a1fdac8cfabda9674d92dea38a0a19afe170`. The hash
  of the kernel on the card equals the build's, and `kernel status` prints
  sha d1ed0578.
- Raw output: [`console.txt`](console.txt) (every console command, boot capture
  and power action, with times), [`card-state.txt`](card-state.txt) (card
  listings and hashes).

## Method

SLM-OS has no clean shutdown: the shell has no `sync`, `shutdown`, `halt` or
`poweroff` command (`help sync` prints "No help available"; command table in
`kernel/src/shell.c`). The closest is `reboot`. So:

- **Case A:** write, read back, `reboot`, read, then power off, wait, power on,
  read.
- **Case B (plain power cut):** write, read back, power off with the shell
  running, wait, power on, read.

Each trial wrote the 15-byte text below to `/mnt/files/p1551.txt` and read it
back before the reboot or power cut. Each off period included a timed 47 s wait
between the two power calls; from the `power_off` result to the `power_on`
result it was 50.9 to 52.9 s.

## Trials

Times are UTC on 2026-12-16, when labctl returned the result.

| Trial | Written (time) | Read back before | After `reboot` | Power off → on | After power-on (time) |
|---|---|---|---|---|---|
| A1 | `trial-A1-7f3c91` (02:15:55) | same text | no file | 02:16:18 → 02:17:11 | **no file** (02:17:28) |
| A2 | `trial-A2-b82e04` (02:17:30) | same text | no file | 02:17:52 → 02:18:43 | **no file** (02:19:01) |
| A3 | `trial-A3-2d56fa` (02:19:02) | same text | no file | 02:19:23 → 02:20:14 | **no file** (02:20:31) |
| B1 | `trial-B1-c41d77` (02:20:32) | same text | – | 02:20:36 → 02:21:27 | **no file** (02:21:43) |
| B2 | `trial-B2-90ae15` (02:21:45) | same text | – | 02:21:48 → 02:22:39 | **no file** (02:22:56) |
| B3 | `trial-B3-5be8d3` (02:22:58) | same text | – | 02:23:01 → 02:23:52 | **no file** (02:24:10) |

"No file" is `cat: /mnt/files/p1551.txt: Read error or is a directory`. That
message does not say the file is missing, so `ls /mnt/files` was also run after
A1 and after B3: `p1551.txt` is not in either listing.

In the case A trials the file was already gone after `reboot`, so their power
cycle adds no separate evidence. Case B is the power-cut evidence.

## Cause

- All 10 boots (7 from power-on, 3 from `reboot`) print
  `Created RAM disk 'ramdisk0'`, `Formatted LittleFS on 'ramdisk0'` and
  `Mounted LittleFS at /mnt/files (device: ramdisk0)`.
- In each boot the SD card is probed only later, after `Scheduler initialized`
  (`sdhci: probing emmc2`, then `sdhci: emmc2 ready`). The card works:
  `kernel status` reads the size of `kernel_2712.img` from it.
- In the code at d1ed0578, `kernel_main()` calls
  `persistent_lfs_store_create()` before `scheduler_init()`.
  `boot_media_acquire()` returns NULL until `boot_media_allow_creates()`, which
  comes after `scheduler_init()` (the #414 gate), so the store is not created,
  the RAM disk is mounted, and nothing tries again.
- The store's image would be `0:/slmstore/files.lfs`. Partition 1 of the card
  had no `slmstore` directory before the run, and its root listing is the same
  after it.

## The May 2026 record

`docs/ssh.md` said that the SSH host key survives `reboot` on the Pi 5, "proven
by `sshd fingerprint` returning the same value". The text came with PR #1000
(983cb0cc, 2026-05-25), which claimed the same for the Jetson's former kexec
boot, and cites no log. No evidence for it was found, and the
record of the hardware pass itself says the opposite:

- [PR #918, comment of 2026-05-24 07:19 UTC](https://github.com/SLM-OS/SLM-Operating-System/pull/918#issuecomment-4527699883)
  (pi-5-2 and jetson-nano-1): the boot log on both boards shows
  `LittleFS mounted at /mnt/files (1 MB RAM fallback)`, the persistence claim
  is "unverified across reboots", and the fingerprint differed between two
  boots (`SHA256:n+JiKzxy...`, then `SHA256:ml78d5EW...`; the comment does not
  say which board).
- [PR #918, comment of 2026-05-24 23:01 UTC](https://github.com/SLM-OS/SLM-Operating-System/pull/918#issuecomment-4530438281):
  cross-reboot persistence is "still blocked on the `/mnt/files`-RAM-backed
  platform gap".
- PR #1000 reports no hardware run; its hardware re-validation item is
  unchecked.

It was the same storage path as in this check: the key is the file
`/mnt/files/etc/ssh/host_ed25519_key`. The gate that causes the RAM disk
(79172296, 2026-04-26) is also older than the host-key code (4989faec,
2026-05-25).

## Not covered

- pi-5-1 was not tested. Both boards run the same mount code.
- SSH was not built into the image, so the host key itself was not tested, only
  the file system it is stored on.
- The policy autoload store (`0:/slmstore/autoload/`) and `kernel stage` use
  the FAT partition directly, not `/mnt/files`, and were not tested.

## Other records with the old claim

`docs/evidence/eviction-review-1/` and `docs/archive/` contain statements that
`/mnt/files` on the Pi 5 is backed by `files.lfs`. They are dated records and
were left as written. The eviction-review-1 conclusion drawn from it (the read
time is LittleFS cost, not SD-card cost) also holds for a RAM disk.

## Board state

As found: off, `kernel_2712.img` sha256 `7218fe57f90ecff0...` restored and
checked, `config.txt` hash unchanged, an older `kernel_2712.img.prev`
(2026-04-26) left alone.
