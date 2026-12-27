# Deploying SLM-OS to a Jetson Orin Nano (UEFI-direct)

The operator guide for the lab's Jetson Orin Nano Super boards: the board
layout, the deploy script, booting a test image and putting the board back,
boot loops, the ways back to SD Linux, and the deploy-side failures. The
`/deploy-and-test` skill (`.claude/skills/deploy-and-test/SKILL.md`) runs
exactly this procedure; where this guide and the skill differ, the skill is
what agents run and this guide should be fixed.

UEFI-direct is the only way SLM-OS boots on a Jetson
([ADR 0018](../adr/0018-jetson-uefi-direct-only.md), #1252). The board's UEFI
firmware starts `slmos.bin` as an EFI application from the NVMe ESP. Any other
entry (for example a kexec from Linux, which the tree no longer supports)
prints `unsupported entry: Jetson boots UEFI-direct only (boot source: direct
load); halting` right after the banner and halts. The kexec history is in
[`../archive/setup/jetson-kexec.md`](../archive/setup/jetson-kexec.md).

Other Jetson material:

- How the EFI hand-off works, what works after a UEFI-direct boot, each
  block's cold bring-up, the findings and the bring-up failure messages:
  [`../jetson-bringup.md`](../jetson-bringup.md). Code comments that cite this
  file for "Findings", "Memory clock", "GA10B cold bring-up", "IMX219 camera"
  or "Operator library on the cold channel" mean that document (moved
  2026-12-08).
- The GPU program's board checks (`slm gpu ...`, "SLM GPU program",
  "Real-model golden", `slm outcheck`, the suite's fixture check):
  [`../design/slm-gpu-program.md`](../design/slm-gpu-program.md#running-the-checks-on-a-board).
- Boot chain, memory map and console: [`../jetson-boot.md`](../jetson-boot.md).
- Lab rules, board policy, power and serial: [`../lab-operations.md`](../lab-operations.md).
- Models for `/boot/models`: [`../tutorials/slm-models.md`](../tutorials/slm-models.md).

---

## Lab rules that apply to every Jetson run

The full rules are in [`../lab-operations.md`](../lab-operations.md); these
are the ones a Jetson deploy hits.

- **labctl MCP tools only** for power, serial and actuators; never the labctl
  CLI, never `picocom`/`nc` on a console, never ser2net restarts.
- **The one non-labctl step** is SSH/SCP to the board's SD Linux, as root with
  the lab host's SSH key. ESP writes and boot-variable changes (BootNext, boot
  entries) go only through `scripts/jetson-uefi-deploy.sh`, which flushes the
  drive and checks every write on disk (#1187). Other SSH use is read-only
  (waiting for SSH, `findmnt`, `lsblk`) or a clean `systemctl poweroff`.
- **The 45 s rule (#1329).** After any OS-initiated poweroff (SD Linux
  `systemctl poweroff`, or an SLM-OS poweroff), never `power_cycle`. Wait for
  ping to stop, `power_off`, wait at least 45 s (check the clock, not a
  guess), then `power_on`. jetson-nano-2 came up silent after a 15 s
  `power_cycle` that followed a poweroff (twice on 2026-12-02, once on
  2026-12-03), after a 3 s off time, and after a 12 s off time (2026-12-08);
  every silent board booted after 45 s or more off. A 10-per-arm trial on
  2026-12-03 booted 10/10 with 15 s, so 45 s is a margin, not a measured
  threshold. A `power_cycle` of a board running SLM-OS (no OS poweroff first)
  is unaffected: no silent boot in about 35 such cycles.
- **Claims and custody.** Claim the board for the whole task with
  `claim_sbc(..., hold="session", custody_id="<task id>")`: a single deploy
  reaches SD Linux twice. Read the claim's custody block, declare every
  change, and release on every path with a statement and the `--check`
  fingerprint ([lab rules](../lab-operations.md#claims-custody-and-release)).
- **One labctl call at a time.** The stdio labctl MCP server serializes calls
  across boards. Keep `boot_test` at 3 runs per call or fewer, and start a
  boot capture only when no other long labctl call is in flight.
- **No BL31/TF-A flashing** (#976): building, flashing and validly verifying
  the patched BL31 is not documented to a standard an agent can follow.
- **Leave the board functional, and declare every change**
  ([board policy](../lab-operations.md#board-policy)). A task may change the
  board as it needs; the ESP and the boot variables do not have to go back
  exactly as found. By default a run still takes its own test image off again.
  The board ends in the power state the task specifies, or as found when the
  task doesn't say, and the release states what a plain power-on boots.

---

## The boards as set up

Both boards: Jetson Orin Nano Super Developer Kit, UEFI 36.4.7, the patched
BL31 (`tools/tfa-patches/0004-*`) needed by the default `JETSON_HW_TICK=ON`
build, JetPack R36.4.7 on the microSD card as the **deploy host** ("SD
Linux", rootfs `/dev/mmcblk0p1`), and an NVMe with an ext4 `APP` partition
and a 4 GiB FAT32 `SLMOS-ESP`. IP addresses, console ports and power outlets
are labctl's (`lab://sbcs`); this guide does not record them. Per-board
software and history: [`../lab-operations.md`](../lab-operations.md).

| | jetson-nano-1 | jetson-nano-2 |
|---|---|---|
| NVMe | 512 GB Samsung: `p1` APP 472.9 GiB, `p2` SLMOS-ESP 4 GiB (read on the board 2026-12-08) | SPCC, 119.2 GiB: `p1` APP 115.2 GiB (sectors 2048-241680383), `p2` SLMOS-ESP 4.0 GiB (241680384-250069646), as grown 2026-12-07 |
| SLM-OS boot entries | `Boot000D` "SLM-OS NVMe", outside BootOrder. There is no "SLM-OS Direct" entry | `Boot0009` "SLM-OS Direct" (first in BootOrder) and `Boot000E` "SLM-OS NVMe" (outside BootOrder), both for `\EFI\SLMOS\SLMOS.efi` |
| BootOrder | `0002,0001,0008,0007,0006,0005,0004,0003,000A,0009,0000,000B,000C` (read 2026-12-08). `0002` is the firmware's own NVMe entry, `0001` is "UEFI SD Device" | `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006` (since 2026-11-30, #25; recorded in `docs/evidence/nic-25/slmos/c4/boot-config.md`). `0008` is the firmware's own NVMe entry |
| A plain power cycle boots | SD Linux: `0002` finds no `\EFI\BOOT\BOOTAA64.efi` and the firmware falls through to the SD card | UEFI-direct SLM-OS through "SLM-OS Direct" |
| SD Linux is reached by | a power cycle, then SSH | the F11 boot manager, [path A](#ways-back-to-sd-linux) |
| Cold boots of a session image | `--session --no-reboot`, then `power_off`, at least 45 s, `power_on` ([To test cold boots](#to-test-cold-boots), #1539) | `boot_test` directly |
| Unattended boot loops | [`jetson-uefi-loop.sh`](#to-test-cold-boots) (warm reboots from Linux, #1311) | `boot_test` directly (cold boots) |

What the ESP holds, on both boards:

| Path | What it is |
|---|---|
| `\EFI\SLMOS\SLMOS.efi` | The board's default SLM-OS image. On jetson-nano-1 it is an old build: deploy a session image for current code |
| `\EFI\SLMOS\SESSION.efi` | A one-boot session image, present only during a run (`--session`, removed by `--session-clear`) |
| `\EFI\SLMOS\SLMOS.efi.prev`, `SLMOS.efi.none` | The backup a replacing deploy leaves until `--restore` or `--clear-prev`. Never present between runs |
| `\EFI\L4T\l4t.efi` | A copy of L4TLauncher, for the UEFI Shell recovery ([path B](#ways-back-to-sd-linux)) |
| `\slmos\models\*.gguf` | Models the EFI stub reads at boot; SLM-OS lists them under `/boot/models` ([Models on the ESP](#models-on-the-esp)) |
| `\slmos\ssh\host_ed25519_key`, `\slmos\ssh\passwd` | sshd's host key and users, read by the EFI stub of a `NET_SSHD=ON` image and kept in kernel memory, never under a path ([SSH host key and users on the ESP](#ssh-host-key-and-users-on-the-esp)). Present only on a board they were installed on |

Never put `\EFI\BOOT\BOOTAA64.efi` on the NVMe ESP except for a deliberate
cold-boot run ([To test cold boots](#to-test-cold-boots)). The firmware's own
NVMe entry boots that path: on jetson-nano-1 that entry (`0002`) is first in
BootOrder, so with the file present every power cycle boots SLM-OS and the
board no longer falls back to SD Linux. Making SLM-OS the default is done with
BootOrder instead, as on jetson-nano-2, which keeps the SD entry as a
fall-through.

---

## Build

```bash
make kernel-clean && make kernel PLATFORM=JETSON_ORIN_NANO   # build/kernel/slmos.bin, a PE32+ image
```

Run it through a login shell (`bash -lc '...'`); a Jetson build can
take longer than 10 minutes. The default build turns on hardware-timer
preemption (`JETSON_HW_TICK=ON`) and the AI scheduler. The GA10B firmware
(`scripts/tools/fetch-ga10b-firmware.sh`; auto-detected at
`~/jetson-ga10b-firmware`) and the operator-library SASS
(`scripts/cuda/ensure-oplib-shaders.sh`, run by the build when nvcc is
installed) must be present for the GPU consumers; without them the kernel
still builds and boots, and every GPU consumer runs on the CPU. Build flags:
[`../building.md`](../building.md).

Record the image's sha256 (the script prints its first 16 hex digits) and the
build's short git sha: after boot, `kernel status` prints
`running kernel: SLM-OS <v> (build <stamp>, sha <short sha>)`, which shows
which image the firmware loaded. Builds in a git worktree deploy as they are:
the script copies from any local path over SCP.

---

## The deploy script

`scripts/jetson-uefi-deploy.sh` runs on the lab host and does everything over
SSH to the board's SD Linux. Every write is one **ESP transaction** (#1187,
#1320):

0. wait up to `ESP_WAIT_SECS` (default 30) for
   `/dev/disk/by-partlabel/SLMOS-ESP` to exist (#1328);
1. `fsck.vfat -n` the ESP, and refuse to write if it reports errors;
2. mount, write, `sync`, unmount;
3. flush the drive's volatile write cache: `fsync` of the partition's block
   device (the kernel sends a FLUSH) and `nvme flush`;
4. drop the page, dentry and buffer caches, so the checks read the drive;
5. `fsck.vfat -n` again, then check every written file's sha256 (and every
   removed file's absence) from a fresh read-only mount.

Only when all of that passes does the script set BootNext and start
`systemctl reboot` in the background (deploy and `--session`; with
`--session --no-reboot`, `systemctl poweroff`), so it returns 0 just before
the board goes down. The flush is what makes a later hard power
cut safe: both drives report a volatile write cache (`write back` in
`/sys/block/nvme0n1/queue/write_cache`), and vfat has no `sync_fs`, so neither
`sync` nor `umount` sends the drive a FLUSH (on jetson-nano-2's SPCC drive
NVMe feature 6, the volatile write cache, read 1 on 2026-12-02). Before #1187
an ESP update made with `sync` and `umount` was lost to a `power_cycle` 22 s
later, and the stale directory entry later cross-linked with `SLMOS.efi`.

| Command | What it does |
|---|---|
| `--check <ip> [sha256]` | Read-only state record: fsck (caches dropped, fresh mount), every file in `\EFI\SLMOS` with size and sha256, a warning if `\EFI\BOOT\BOOTAA64.efi` exists, BootCurrent, BootNext, BootOrder and the "SLM-OS" entries. With a sha256 (full, or a prefix of at least 16 hex digits) it also exits non-zero if `SLMOS.efi` differs |
| `--session <ip> <image>` | **The default for a test run.** Writes `SESSION.efi`, creates the entry "SLM-OS Session" if it is missing (outside BootOrder, so only BootNext boots it), sets BootNext to it and reboots. `SLMOS.efi` is untouched, so the next plain power cycle boots the board's usual default. Shown on jetson-nano-2 on 2026-12-02: a session image built at `90bb8063` booted through BootNext to "SLM-OS Session" (Boot000F) while `SLMOS.efi` held the as-found image, and the next plain `power_cycle` booted the as-found image again (`kernel status` sha `c5e1e44e`) |
| `--session --no-reboot <ip> <image>` | **A cold boot of a session image** (#1539; the two options go in either order, both before `<ip>`: for every command, an option after the IP or a surplus argument is a usage error, exit 2, before the board is contacted). The same write, checks and BootNext to "SLM-OS Session" as `--session`, then `systemctl poweroff` instead of the reboot. The caller waits for ping to stop, then `power_off`, at least 45 s, `power_on` (#1329, never `power_cycle` after an OS poweroff): the firmware consumes BootNext on that power-on boot, so SLM-OS starts cold, not from a warm reset out of SD Linux (#1541). Used for measurements that need a power-on boot and for counted cold boots on jetson-nano-1. With any other mode (deploy, `--check`, `--restore`, `--session-clear`, `--bootnext`, `--put`, ...) or with `BOOT=none` it is a usage error (exit 2) and nothing is touched |
| `--session-clear <ip>` | Deletes `SESSION.efi`, the "SLM-OS Session" entry, and a BootNext still pointing at it |
| `<ip> <image>` | Replacing deploy: copies to `SLMOS.new`, renames `SLMOS.efi` to `SLMOS.efi.prev`, then `SLMOS.new` to `SLMOS.efi`; BootNext "SLM-OS NVMe" and reboot. `BOOT=none`: no BootNext and no reboot. With no `SLMOS.efi` on the ESP it writes an empty `SLMOS.efi.none` marker (`NO_ORIGINAL`) |
| `--restore <ip>` | Renames `SLMOS.efi.prev` back over `SLMOS.efi` (after `NO_ORIGINAL`, deletes `SLMOS.efi` and the marker). No reboot |
| `--clear-prev <ip>` | Deletes `SLMOS.efi.prev` and the marker, after a deliberate keep |
| `--bootnext <ip>` / `--clear-bootnext <ip>` | BootNext to "SLM-OS NVMe" and reboot, or delete a pending BootNext. No ESP write |
| `--put <ip> <file> <esp-path>` / `--rm <ip> <esp-path>` | Any other ESP write or delete, with the same transaction. `--put` creates directories; `--rm` removes one empty parent directory |
| `--ssh-state <ip> <dir>` / `--ssh-state-clear <ip>` | Make `\slmos\ssh` hold the `host_ed25519_key` and `passwd` of `<dir>` (made by `scripts/slmos-ssh-state.py`), or remove both (#1400). Same transaction; no BootNext, no reboot. Each file is checked on the host first with the boot's own rules (header, SHA-256, user lines, and that the key's public half belongs to its seed) and a file the boot would refuse is not copied (exit 7). The check and the upload use a private snapshot of the two files taken when the script starts, every staged file's sha256 is compared with it on the board before the ESP is mounted for writing (`STAGING_MISMATCH`, exit 8: nothing on the ESP changed; the same comparison covers a deployed image and `--put`), and the two files are installed as a pair behind an install marker (temporaries read back, marker, renames, marker removed: [What an interrupted install leaves](#what-an-interrupted-install-leaves); `PARTIAL_INSTALL`, exit 9, when a run stops after the marker; `SSH_STATE_BAD_ESP`, exit 10, when a directory is in the way). `--put` and `--rm` refuse a path in `slmos/ssh`. Each of the two names in `<dir>` must be a readable regular file or absent: anything else (a directory, a dangling link, an unreadable file) is a usage error, exit 2, before the board is contacted; a file `<dir>` lacks is removed from the ESP. Staged in a private `mktemp -d` directory in the board's `/dev/shm` and deleted by the script on the board and again from the host on every exit; if the board cannot be reached for that, the script prints `WARNING: STAGED_COPIES_LEFT` with the directory's name and exits non-zero. `--check` lists the directory: size, sha256 prefix, the key's public fingerprint, the user names, no contents; a file whose header checksum does not match is marked `SHA-256 mismatch (damaged): the boot will refuse it`. `SSH_STATE_UNCHECKED=1` copies a file the host check refuses: only for testing the boot's refusal on a board |

`PREV` controls an existing backup in a replacing deploy: `refuse` (default)
stops with `PREV_EXISTS`; `replace` makes the current image the new backup;
`none` overwrites `SLMOS.efi` and leaves any backup alone.

Exit status:

| Exit | Meaning | What to do |
|---|---|---|
| 0 | Every check passed; for deploy and `--session` the reboot has started (with `--no-reboot`, the poweroff) | Compare the printed `esp: EFI/SLMOS/<file> sha256=<16 hex>` with the build, then capture the boot at once (after `--no-reboot`: wait for ping to stop, `power_off`, at least 45 s, `power_on`, then capture) |
| 1 | Anything else: fsck, checksum, SSH, a missing entry. No BootNext was set and no reboot or poweroff started | Read which step failed. `fsck ... BEFORE the write`: nothing was written. `fsck ... AFTER the write` or `checksum mismatch`: the ESP is in an unknown state; run `--check`, don't repair it, don't power-cycle into it, stop and ask. SSH or SCP errors: run `--check` and compare with the before record |
| 2 | Usage error (also a bad `BOOT`, `PREV` or `ESP_WAIT_SECS`, two mode options, no board IP, an option after the board IP, a surplus or missing argument, or `--no-reboot` outside `--session` or with `BOOT=none`) | Fix the command |
| 3 | `PREV_EXISTS`: an earlier run left `SLMOS.efi.prev`, which may be the board's real original. Nothing written | Stop and ask. If that run was a deliberate keep, rerun with `PREV=replace` or `--clear-prev` first |
| 4 | `NOTHING_TO_RESTORE` (`--restore` with neither a backup nor a marker) | The deploy never got as far as the backup: compare `--check` with the before record |
| 5 | `ESP_NOT_PRESENT` ("ESP device not present"): the ESP device node was not there 30 s after SSH answered. Nothing read or written; not a FAT error | Right after SD Linux boots, SSH can answer before udev has probed the NVMe (#1328; the link appeared about 6 s later). Rerun the same command once after 10 s. A second exit 5 means the disk or its partition table is missing: stop and report it |
| 6 | `NOT_PE`: `jetson-uefi-deploy: NOT_PE: <file> is not a PE image (<reason>); nothing was copied`. The image (or an `.efi` given to `--put`) has no MZ header or no PE signature; refused on the host before any SSH | Fix the build or the path (`build/kernel/slmos.bin` from a Jetson build, not the ELF or a Pi 5 image) |
| 7 | `SSH_STATE_REFUSED` (`--ssh-state`): a file in the directory would be refused at boot. Refused on the host before any SSH; nothing copied | `scripts/slmos-ssh-state.py check <file>` names the reason; make the file again with that tool |
| 8 | `STAGING_MISMATCH`: a file staged on the board (the image, a `--put` file, a `--ssh-state` file) does not have the sha256 of the file the host checked. The ESP was not mounted for writing | Run the command again; a second mismatch points at the link or the board's RAM, so stop and report it |
| 9 | `PARTIAL_INSTALL` (`--ssh-state`, `--ssh-state-clear`): the install stopped after its marker was written. The script lists the five names in `slmos/ssh` with their hashes. While the marker is there a boot refuses both files and does not start sshd | Run `--ssh-state <ip> <dir>` again, or `--ssh-state-clear <ip>`; `--check <ip>` shows the state ([What an interrupted install leaves](#what-an-interrupted-install-leaves)) |
| 10 | `SSH_STATE_BAD_ESP`: the check before the install (step S0) did not pass. A directory (or other non-file) is under one of the install's names in `slmos/ssh`, or `slmos` / `slmos/ssh` is not a directory; or the check itself could not be completed (a mount or a lookup failed: exit 10 whatever status that command returned). Nothing changed. (The `fsck` before any write runs earlier, for every mode, and a dirty FAT there is exit 1) | Look with `--check <ip>`; an odd entry was not made by this script, so stop and ask before removing it. After a failed mount or lookup, run the command again |
| 11 | `SSH_STATE_TEST_CUT` stopped the install on purpose (testing only). Nothing tidied | Finish with `--ssh-state` or `--ssh-state-clear` |

`make test` runs `scripts/tests/test-jetson-uefi-deploy.sh`, which checks the
transaction order and the failure paths (dirty FAT before or after, a lost
write, a missing ESP node, a non-PE image refused with exit 6) against stubbed
board commands, and `--session --no-reboot`: BootNext to the session entry,
then `systemctl poweroff` and no reboot, BootOrder untouched, no BootNext or
poweroff after a failed check, and the refused combinations.

---

## A test run, step by step

This is the skill's single run on either board. It boots a session image once
and takes it off again. `<ip>` is the board's `primary_ip` in the labctl MCP
resource `lab://sbcs` (SD Linux answers on it). No labctl tool returns it, so
an agent needs MCP resource access (in Claude Code, `ReadMcpResourceTool`,
loaded through ToolSearch); an agent without it asks whoever started it. SSH
logs in as root. Use only that address, not the hostname: on the lab host
`slmos-1.local` resolves to the USB-C link `192.168.55.1` (L4T's USB gadget
default, not a lab address). The image is the
`make kernel` build above; running the test-suite kernel on a board is not
covered by this guide.
Every `serial_send`, `power_cycle` and `power_off` below takes a confirm-token
round trip ([lab rules](../lab-operations.md#rules)); fetching two tokens in
one message and confirming both in the next works.

1. **Check the live state** before trusting this guide:
   `run_health_check(<sbc>)` (note the starting power state), `list_claims`
   (stop if someone else holds the board), `bindings_list(<sbc>)` and
   `actuation_status(<sbc>, "recovery_mode")`, which must read `released`
   ([Troubleshooting](#troubleshooting) if not).
2. **Claim** with `claim_sbc(<sbc>, hold="session", reason=..., custody_id="<task id>")`
   and read the result's `custody` block. `activity_since_your_release: false`:
   proceed. `true` (another holder, actions outside any claim, or the task's
   first claim), or a `warning`: compare step 5's before record (and
   `kernel status` if SLM-OS is running) with `last_fingerprint` and the
   holders' statements, and report what changed. Custody does not see
   changes made over SSH, so step 5 runs on every deploy.
3. **Record what is running.** If the board is on: SD Linux if
   `ssh root@<ip> findmnt -n -o SOURCE /` answers `/dev/mmcblk0p1`;
   otherwise `serial_send(<sbc>, data="kernel status",
   capture_until="running kernel", capture_timeout=10)` shows a running
   SLM-OS and its build. Step 9 returns the board to it unless the task
   specifies an end state. If neither answers but the outlet is on,
   `power_read(<sbc>)` tells the two cases apart. About 0 W: the OS powered
   itself off (one reading on record: jetson-nano-2, 0.0 W after SLM-OS
   `shutdown`, 2026-12-16; none after a Linux poweroff); count it as off, and
   the next power-up is `power_off`, at least 45 s, `power_on`. Several
   watts (an idle Jetson reads about 8 to 14 W): running, booting or hung.
   `serial_capture(<sbc>, timeout=20, tail=40)` and an empty `serial_send` show which; no output at all means hung, or held in USB
   Force Recovery (step 1). SD Linux may be what hung, so ask the owner before
   cutting the power, unless this run itself saw SLM-OS start last.
4. **Reach SD Linux** if it is not already there (on a board at `slmos>`,
   `shutdown` comes before any `power_off`: "Power" in
   [`lab-operations.md`](../lab-operations.md)).
   jetson-nano-1:
   `power_cycle(<sbc>)` (or, after an OS poweroff, `power_off`, 45 s,
   `power_on`; found with the outlet off, `power_on` at least 45 s after the
   health check), then wait for SSH, up to about 200 s:
   `until ssh -o BatchMode=yes -o ConnectTimeout=5 root@<ip> true; do sleep 5; done`.
   jetson-nano-2: [path A](#ways-back-to-sd-linux).
5. **Before record:** `scripts/jetson-uefi-deploy.sh --check <ip>`. Keep the
   output. `--check` prints an `efi: BootNext` line only when BootNext is
   set, and a session line only when a session file or entry exists; no such
   line means none. Stop and ask if fsck reports errors (exit 5 is not that: retry
   once after 10 s), if `SLMOS.efi.prev`, `SLMOS.efi.none`, `SESSION.efi` or
   an "SLM-OS Session" entry is already there (`--session-clear <ip>` removes
   a leftover session, with the owner's agreement), if BootNext is set
   (`--clear-bootnext <ip>`), if the script warns that `\EFI\BOOT\BOOTAA64.efi`
   is present, or if BootOrder differs from [the table above](#the-boards-as-set-up).
6. **Deploy:** `scripts/jetson-uefi-deploy.sh --session <ip> build/kernel/slmos.bin`
   (it waits up to 240 s for SSH itself). On exit 0 the board is rebooting.
   Declare the changes: `SESSION.efi` written, the "SLM-OS Session" entry
   (if it was created) and BootNext; revert with `--session-clear <ip>`.
   Declare each with labctl's `record_change` (#86) as it is made, and list
   them in the release summary too.
7. **Capture the boot at once:**
   `serial_capture(<sbc>, timeout=120, until_pattern="slmos>|PANIC|panic|Unhandled Exception|L4TLauncher|login:")`.
   Scan all of it: an `[ERROR]` line that is not on the deploy skill's
   known-errors list fails the boot.
   The banner comes about 40 s after the script's reboot and `slmos>` a few
   seconds later (jetson-nano-2, 2026-12-02); on jetson-nano-1 `slmos>` came
   36.5 s after the script returned (2026-12-08, build `296a68c6`). If the capture times out with
   no failure line, the prompt may be mixed into DHCP lines: send
   `serial_send(<sbc>, data="", capture_until="slmos>", capture_timeout=10)`.
   `L4TLauncher` or `login:` means the firmware booted SD Linux instead
   ([Troubleshooting](#troubleshooting)).
8. **Confirm the image and test:** `kernel status` must show the build's
   short sha; a different sha means another image booted (FAIL). Then the
   commands under test, each with `capture_until="slmos>"`. Right after boot
   the first reply sometimes arrives with the next send; send again if a
   reply is empty or belongs to the previous command. Expected and harmless:
   a `serial_send` result that reports "pattern 'None' matched" or shows
   `slmos>` twice, `boot volume: unavailable (no SDHCI controller, ...)` in
   `kernel status` (the Jetson has no SD boot volume in SLM-OS), and `eth0` at
   `10.0.2.15` (SLM-OS's built-in placeholder) in the boot log before DHCP
   answers.
9. **Take the session image off and leave the board functional.** Reach SD
   Linux (step 4), then `scripts/jetson-uefi-deploy.sh --session-clear <ip>`
   and `scripts/jetson-uefi-deploy.sh --check <ip> <the 16 hex digits of SLMOS.efi's sha256 the before record printed>`.
   Any difference between the before and after listings and boot variables
   (BootCurrent aside) must be a declared change; a BootNext that was not in
   the before record is cleared with `--clear-bootnext <ip>`. The after
   output is the release fingerprint. Then leave the board in the state the
   task specifies, or as step 3 found it when the task doesn't say, and
   state it:
   - **off:** `ssh root@<ip> systemctl poweroff`, wait for ping to stop
     (about 20 s), `power_off(<sbc>)`;
   - **SLM-OS (jetson-nano-2):** `systemctl poweroff`, ping stops,
     `power_off`, at least 45 s, `power_on`, capture to `slmos>` and check
     that `kernel status` shows the sha step 3 recorded;
   - **SD Linux:** leave it there;
   - **jetson-nano-1 found running SLM-OS:** leave it at SD Linux, its
     power-on default, and say so in the release (the SLM-OS came from a
     one-shot BootNext);
   - **found in an unknown state:** leave it on at its power-on default, SD
     Linux on jetson-nano-1 and SLM-OS on jetson-nano-2, and say so.
10. **Release** on every path with a statement:
    `release_sbc(<sbc>, summary=<what was done and each change>,
    functional_state=<what a plain power-on boots now, and on or off>,
    functional="yes"|"no"|"unknown", fingerprint={"SLMOS.efi sha256": ...,
    "BootOrder": ..., "BootNext": ..., "SLM-OS entries": ..., "SESSION.efi": "absent",
    "running": <kernel status sha | "SD Linux" | "off">})`. Report the same
    in the run's summary.

Replacing deploys (`--keep`, `--replace-default`, or the jetson-nano-2 boot
loop) use `<ip> <image>` instead and end with `--restore <ip>`, or with
`--clear-prev <ip>` when the new image is meant to stay. On jetson-nano-2 a
replacing deploy changes every later user's power-on image until it is
restored: finish the restore before the claim goes, or declare the new image
as the board's power-on default in the release statement.

**Power.** `power_read(<sbc>)` gives the board's wall power at its plug
outlet. To measure a run, bracket it with two reads and use their
`server_time` values as the window; the method is in
[lab-operations.md, "Measuring power"](../lab-operations.md#measuring-power).

---

## SSH host key and users on the ESP

A `NET_SSHD=ON` image reads sshd's host key and user file from
`\slmos\ssh` at boot (#1400). Without them it makes a host key for that
boot only and has no users, and its boot log says so. The files are made on
the host and installed with the board at SD Linux:

```bash
scripts/slmos-ssh-state.py keygen  <dir>          # once per board; prints the fingerprint
scripts/slmos-ssh-state.py adduser <dir> <name>   # asks for the password twice
scripts/jetson-uefi-deploy.sh --ssh-state <ip> <dir>
scripts/jetson-uefi-deploy.sh --check <ip>        # lists slmos/ssh, no contents
```

`<dir>` holds a private key and password hashes (mode 0700, files 0600;
the tool refuses an existing directory that other users can read or
enter): it stays outside the repository, one directory per board. The next SLM-OS
boot then prints `[SSHD] host key: from the boot partition (...), SHA256:...`
with the fingerprint `keygen` printed, and `[SSHD] users: <n> from the boot
partition (...)`. A damaged file is refused at boot with its name and the
reason, and sshd does not start with a refused key. Changes made on the
board (`adduser`, `passwd`, `deluser`, `sshd regenerate-host-key`) last
until the next reboot; a lasting change is made in `<dir>` and installed
again. The boot lines, the file format and the refusals are in
[`ssh.md`](../ssh.md#the-host-key-and-users-on-a-jetson); who can read or
replace the files is in
[`security.md`](../security.md#ssh-host-key-and-user-file-on-the-jetson).
`--ssh-state-clear <ip>` removes both files, any temporary file and the
install marker.

The stub reads these files only from the volume the image was loaded from,
which for every Jetson boot entry ("SLM-OS NVMe", "SLM-OS Direct",
"SLM-OS Session") is the NVMe ESP. A `\slmos\ssh` on any other volume (an
SD card, a USB drive) is never read.

### What an interrupted install leaves

The two files are a pair and are installed as one. Names in `slmos/ssh`:
`K` = `host_ed25519_key`, `P` = `passwd`, `K.new` and `P.new` (temporary
files, never read by a boot), and `M` = `installing`, the install marker.
A boot that finds `M` reads neither file, refuses both and does not start
sshd. The steps (the same list is the comment at `ssh_state_install` in
the script):

| Step | What it does |
|---|---|
| S0 | Preflight on a read-only mount: `slmos` and `slmos/ssh` are directories or absent, the five names regular files or absent. Prints the fingerprint of the host key on the board and of the one this run installs, and whether the key changes |
| S1 | Write each new file as `<name>.new`, flush, `fsck`, read back from a fresh read-only mount, compare with the hash of the file the host checked |
| S2 | Write `M`, flush, `fsck`, see it on a fresh mount |
| S3 | `mv -fT <name>.new <name>` for each new file, delete a file `<dir>` lacks and any leftover `.new`; flush, `fsck`, check every hash and absence on a fresh mount, `M` still there |
| S4 | Delete `M` (`--ssh-state-clear`: and the directory); flush, `fsck`, check on a fresh mount |

"Fails" below is an error the script sees, after which its exit handler
runs (a lost SSH connection is one: the handler does its work before it
prints, and ignores the hang-up); "cut" is a power cut or a lost board,
where nothing more runs.

| Stops in | On the ESP afterwards | Script says | The next boot |
|---|---|---|---|
| Before S0: the `fsck` that precedes every write finds errors | Unchanged | `fsck reported errors BEFORE the write`, exit 1 | As before |
| S0 (an odd entry, or a mount or lookup of the check failed) | Unchanged | `SSH_STATE_BAD_ESP`, exit 10 | As before |
| S1 or later, fails, and the ESP cannot be mounted or listed afterwards | Not known | `PARTIAL_INSTALL`, exit 9, "what is on the ESP now is not known"; run `--check` | With `M`: both refused. Without: whatever pair is there |
| S1, fails | Old `K`, `P`; the run's `.new` files removed | exit 1, "stopped before any file in use was changed" | As before |
| S1, fails and a flush of the drive fails in the removal | Old `K`, `P` in use; whether the `.new` files are gone from the drive is not known | `SSH_STATE_LEFTOVER`, exit 1, "a flush of the drive failed ... does not say that the ESP is as it was" | As before (`.new` is not read) |
| S1, fails and the removal fails too, or fails on an `fsck` error (nothing is removed from a FAT that `fsck` does not pass, #1187) | Old `K`, `P`, a `.new` file | `SSH_STATE_LEFTOVER`, exit 1 | As before (`.new` is not read) |
| S1, cut | Old `K`, `P`, perhaps `.new` files | nothing | As before |
| S2, fails | Old `K`, `P`; `M` and the `.new` files removed | exit 1, "stopped before any file in use was changed" | As before |
| S2, fails and `M` cannot be removed, or fails on an `fsck` error (nothing is removed), or `M` was an earlier install's (never removed by a run that did not finish) | Old `K`, `P`, `M`, perhaps `.new` | `PARTIAL_INSTALL`, exit 9 | Both refused, sshd not started |
| S2, fails and a flush of the drive fails in the removal | Old `K`, `P`; whether `M` is gone from the drive is not known | `PARTIAL_INSTALL`, exit 9, "a flush of the drive failed ... the marker may still be there" | With `M`: both refused. Without: as before |
| S2, cut | Old `K`, `P`, the `.new` files, perhaps `M` | nothing | With `M`: both refused. Without: as before |
| S3, fails or cut | Any mix of old and new `K`, `P` (for example the new key and the old user file after a failed second rename), perhaps a `.new`, and `M`. Nothing is tidied | `PARTIAL_INSTALL`, exit 9, with the five names and their hashes | Both refused, sshd not started |
| S4, fails or cut | New `K`, `P`, perhaps `M` (after a failed flush `M` may be absent from the listing and back after a power cycle; the script says so) | `PARTIAL_INSTALL`, exit 9 | With `M`: both refused. Without: the new pair |
| Done | New `K`, `P` (or neither), no `.new`, no `M` | exit 0 | The new pair |

So a boot never uses one old and one new file: the pair is mixed only
during S3, and `M` is on the drive (flushed, and seen on a fresh mount)
before S3 starts and removed only after S3's result was checked. The
states with `M` end by running `--ssh-state <ip> <dir>` again (it finds
`M`, goes through the same steps and removes it at its own S4; if that run
fails before S4 it leaves the earlier `M`), or `--ssh-state-clear <ip>`.
`--check <ip>` reports both leftovers on a line of their own:
`esp: WARNING PARTIAL_INSTALL: slmos/ssh/installing is there ...` and
`esp: WARNING SSH_STATE_LEFTOVER: <names> ...`, and still exits 0. A
tree of another shape (a regular file or a link named `slmos` or
`slmos/ssh`) is printed as `esp:   slmos/ssh: MALFORMED: ...` with
`esp: WARNING SSH_STATE_BAD_ESP: ...`, never as "none"; a lookup that
fails ends `--check` with exit 1, because what the ESP holds is then not
known.

**Absent means seen absent.** In every step, and on the host, a name
counts as absent only when a listing of its directory succeeded and lacks
it. A lookup that fails is an error with its step's exit code (S0: 10;
S1 and S2: 1, or 9 as in the table; S3 and S4: 9; a failed listing of
`<dir>` on the host: 2, before the board is contacted). So
`--ssh-state-clear` cannot report a removal over files that are still
there, a run cannot take an earlier install's marker for its own, and a
failed listing on the host cannot schedule the removal of a file from the
ESP. The exit code is the step's whatever status the failing command
returned (`mount` 32, `nvme` 5 and so on).

**The cleanup on the host.** The private snapshot of `<dir>` is deleted
on every exit. If that fails, the run prints `SNAPSHOT_LEFT` with the
path and exits non-zero, and still deletes the staged copies on the board
(or prints `STAGED_COPIES_LEFT`).

**One operator per board, one run at a time.** Nothing locks the ESP
against a second `--ssh-state` or `--ssh-state-clear` run on the same
board: two at once can interleave their steps and leave the host key of
one directory beside the user file of the other, with no marker. Nothing
ties a state directory to a board either; the two fingerprint lines of
S0 are the check. In the lab the labctl claim on the board keeps a second
operator away. A transaction lock on the board and a file lock on the
host directory are tracked in #1924.
`--put` and `--rm` refuse a path in `slmos/ssh` (FAT names ignore case), so
the files change only through these steps.

`SSH_STATE_TEST_CUT=temp|marker|change1|changes` (testing only) stops an
install after S1, after S2, after the first change of S3 or after its last
one the way a cut would, with the drive flushed and nothing tidied (exit
11). The shim tests use it, and so did the board run that booted an
unfinished install
([evidence](../evidence/1400-ssh-persist/README.md)).

The rename in S3 replaces a file that is there. That was checked on the
NVMe ESP itself (vfat on the board's SD Linux), not only against the test
shims: a run that replaces an installed pair prints, for each file,
`renamed over the file in use: was <old sha256>, now <new sha256>` from a
fresh mount after the drive cache was flushed
([evidence](../evidence/1400-ssh-persist/README.md)).

The files are a board change like any other ESP write: an agent records
them with `record_change`, and its release statement says whether they
stay.

---

## Models on the ESP

The EFI stub reads `\slmos\models\*.gguf` through the firmware's file
protocols before ExitBootServices, so a model is in memory after a cold boot
with no host involved ([ADR 0002](../adr/0002-uefi-model-delivery.md)). Both
lab ESPs are 4 GiB and hold the pinned Qwen2.5-1.5B Q4_K_M GGUF
(`qwen2.5-1.5b-instruct-q4_k_m.gguf`, 1.1 GB, sha256 `6a1a2eb6...`, the
`scripts/fetch-slm.sh` pin); jetson-nano-2 also holds
`llama-3.2-1b-instruct-q4_k_m.gguf` (since 2026-12-07/08, #1431). Add or
replace a model from the host, with the board at SD Linux:

```bash
scripts/fetch-slm.sh                      # verified download into build/slm-models/
scripts/jetson-uefi-deploy.sh --put <ip> \
    build/slm-models/qwen2.5-1.5b-instruct-q4_k_m.gguf \
    slmos/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
```

Then, after a UEFI-direct boot:

```
slmos> ls /boot/models
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
```

Limits: 4 files, 2 GiB per file, and half of the `0x100000000..0x240000000`
window in total; ASCII names of at most 63 bytes. NVMe volumes are read first
(1.04 GiB in 780 ms from NVMe, 68 s from the SD card, c69438a2), and the first
copy of a name wins. Any failure prints a `[slmos] model` line and the boot
continues without that file; `Boot model ...: failed its check` means the
kernel's magic and hash check dropped it. `slm load` on these paths is
zero-copy. Model details: [`../tutorials/slm-models.md`](../tutorials/slm-models.md).

### Growing a 512 MiB ESP

A board provisioned with the old 512 MiB ESP cannot hold a model. This is
owner-approved work outside the rule that ESP writes go only through the
deploy script: it repartitions the drive by hand. Both lab boards were grown
to 4 GiB this way (jetson-nano-1 on 2026-12-07, D1 prep;
jetson-nano-2 on 2026-12-07 for the lock gauntlet; logs and backups in
`~/slmos-ref/derivatives/nano1-esp/` and `nano2-esp/`). This is a
partition-table change on the board's NVMe: back up first, and run it from SD
Linux with neither NVMe partition mounted. The example numbers are
jetson-nano-2's 119.2 GiB drive (`p2` runs from sector 241680384 to the last
usable sector, 250069646); take the real ones from `sgdisk -p`, with `p2`
about 4 GiB and starting on a 2048-sector boundary.

```bash
DEV=/dev/nvme0n1
sgdisk --backup=/root/nvme0n1-gpt-backup-$(date +%Y%m%d).bin $DEV
sgdisk -i 1 $DEV; sgdisk -i 2 $DEV           # note both partition GUIDs
blkid ${DEV}p2                               # note the FAT volume ID (e.g. CD0A-3B5C)

# 1. Save the ESP's files.
mkdir -p /tmp/esp-old /tmp/esp-save
mount -o ro ${DEV}p2 /tmp/esp-old && cp -a /tmp/esp-old/. /tmp/esp-save/ && umount /tmp/esp-old

# 2. Shrink the ext4 below the new end, then rewrite both partitions with the
#    same starts, GUIDs and names.
e2fsck -f -y ${DEV}p1
resize2fs ${DEV}p1 <blocks below the new p1 size>
sgdisk -d 2 -d 1 \
  -n 1:2048:241680383 -t 1:8300 -c 1:APP -u 1:<p1 GUID> \
  -n 2:241680384:250069646 -t 2:EF00 -c 2:SLMOS-ESP -u 2:<p2 GUID> $DEV
partprobe $DEV && udevadm settle
e2fsck -f -y ${DEV}p1 && resize2fs ${DEV}p1  # grow back to fill p1

# 3. New FAT with the old volume ID, files back, flushed and checked.
mkfs.vfat -F 32 -n SLMOS-ESP -i <volume ID without the dash> ${DEV}p2
mkdir -p /tmp/esp-new && mount ${DEV}p2 /tmp/esp-new
cp -a /tmp/esp-save/. /tmp/esp-new/ && sync && umount /tmp/esp-new
blockdev --flushbufs ${DEV}p2 && echo 3 > /proc/sys/vm/drop_caches
fsck.vfat -n ${DEV}p2

# 4. The ESP starts elsewhere now, so recreate the SLM-OS entries with their
#    old numbers and put BootOrder back as it was.
order=$(efibootmgr | sed -n 's/^BootOrder: //p')
efibootmgr -q -b <NVMe entry> -B
efibootmgr -q -C -b <NVMe entry> -d $DEV -p 2 -L 'SLM-OS NVMe' -l '\EFI\SLMOS\SLMOS.efi'
#    (and the same for "SLM-OS Direct" on a board that has it)
efibootmgr -q -o "$order"
```

`blockdev --flushbufs` may not send the drive a FLUSH (see the deploy
script's transaction above): run `nvme flush /dev/nvme0n1` as well, and power
nothing off until `--check` has passed. Then add the models with `--put`
(above) and run `--check <ip>`: fsck clean, the same `SLMOS.efi` sha256 as
before, the same boot entries and BootOrder.

---

## Ways back to SD Linux

A running SLM-OS answers on its own addresses (telnet, and SSH in a
`NET_SSHD=ON` build); SD Linux is not reachable until the board boots it.

- **jetson-nano-1:** `power_cycle` (or, after an OS poweroff, `power_off`,
  45 s, `power_on`). BootNext was consumed by the SLM-OS boot, so the firmware
  follows BootOrder and falls through to the SD card. SSH answers about 65 s
  after power-on.
- **jetson-nano-2:** a plain power cycle boots SLM-OS (BootOrder starts
  `0009`), so go through the firmware's boot manager.

**A. Boot manager over serial (jetson-nano-2).** The firmware prints
`F11   to enter Boot Manager Menu.` about 18 s after `power_cycle` returns and
takes F11 only during the next 5 s. Keys sent before the prompt are dropped,
not buffered (two bursts of 40-50 F11s, one during MB1 and one just after the
UEFI banner, were both lost), and a labctl confirmation round trip is slower
than the window, so every token is fetched first:

1. Get confirmation tokens for, in this order: `power_cycle(<sbc>)`; call A
   `serial_send(<sbc>, keys=["F11","F11","F11","F11","F11"], capture_timeout=8, capture_until="UEFI SD Device")`;
   call B `serial_send(<sbc>, keys=["Down","Enter"], capture_timeout=5)`.
   Each token is single-use and expires 120 s after it was issued, so all
   three must be used within 120 s of the first.
2. **In one message, as consecutive tool calls:** confirm the `power_cycle`;
   `serial_capture(<sbc>, timeout=60, until_pattern="Boot Manager", tail=1)`;
   confirm call A. labctl runs them in order, so call A leaves the moment the
   prompt capture returns. That gave 21 of 21 menu entries on 2026-12-02,
   against 9 misses in 31 when the agent took a turn (10-12 s) between the
   capture and call A. Never put two `serial_capture` calls in one message:
   they run at the same time and split the console stream.
3. Call A's capture shows the menu ("Please select boot device:",
   `SLM-OS Direct` first, `UEFI SD Device` second). The extra F11s leave the
   highlight on the first entry (22 menu entries, 2026-12-02).
4. Confirm call B. Its capture must show `L4TLauncher: Attempting Direct Boot`.
   The menu waits: it stayed open 10-15 s while a fresh token was fetched.
5. SSH answers 20-25 s after call B. Check with `findmnt -n -o SOURCE /`
   (`/dev/mmcblk0p1`).

If call A's capture shows SLM-OS boot lines, the window was missed. If call B's
shows them, `Down` was lost and `Enter` picked "SLM-OS Direct" (2 of 23 menu
entries on 2026-12-02, cause not established). Either way start again from
step 1 with new tokens. Each miss costs about 1.5 minutes. A server-side
expect-and-send in labctl, which would remove the timing problem, is requested
as Embedded-Lab-Control#83 (open).

After an OS poweroff (the plug on, the OS off), use `power_off`, at least
45 s, then `power_on` in place of the `power_cycle`: confirm the `power_off`
and wait the 45 s first, then fetch the tokens for call A and call B
(`power_on` needs no token), and issue `power_on`, the prompt capture and call
A in one message. The F11 prompt then comes about 18 s after `power_on`
returns.

**B. UEFI Shell (recovery when SD Linux itself is broken).** Same menu,
entry "UEFI Shell" (call B as `keys=["Down","Down","Down","Enter"]`, fetched
before the power cycle; three Downs is the count for the current order,
where UEFI Shell is the fourth entry. Path B itself was verified with the
as-found order, where the shell sat third, so to check the entry's position
on the screen first, send the Downs and the Enter as separate calls inside the
10-15 s the menu stays open). FS3 is the NVMe SLMOS-ESP: type `FS3:`, then
`\EFI\L4T\l4t.efi`, one short command per line (long lines get mangled on this
console). L4TLauncher then boots the NVMe rootfs (`/dev/nvme0n1p1`), from
which `/dev/mmcblk0p1` can be mounted and repaired (the UEFI Shell itself
sees the SD ext4 rootfs read-only). Verified on jetson-nano-2 with the as-found
boot order, before 2026-11-30.

Restoring jetson-nano-2's as-found order (SD Linux first by fall-through),
from SD Linux, only with the owner's agreement:

```
efibootmgr -o 0008,0001,0007,0009,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006
```

---

## Boot reliability

CLAUDE.md requires at least 10 cold boots for changes to boot, platform init,
firmware, the timer, interrupts, the scheduler or SMP, and not for docs, host
tools or runtime-only changes. Cold means a power-on boot of SLM-OS, so the
series runs on jetson-nano-2, or on jetson-nano-1 with `--session --no-reboot`
(#1539, [To test cold boots](#to-test-cold-boots)); the jetson-nano-1 hook loop
below is extra evidence only. `boot_test` takes at most
3 runs per call in this lab; repeat it until N runs are done and sum the
results. A result that starts with `Stopped:` makes the series incomplete, not a
pass rate. A boot passes when it reaches `slmos>` and prints no `[ERROR]` line
other than those on the deploy skill's known-errors list. `boot_test` matches
only the pattern, so give each call its own `output_dir` under
`/var/lib/labctl/output/`, scan each run's file, and run `kernel status` after
the last call. The series stops at the first failed boot: capture diagnostics,
report, and after a fix run the whole series again. Always leave out
`boot_test`'s `image` and `dest` on a Jetson.

**jetson-nano-2** (cold boots): every power cycle boots `SLMOS.efi`.

1. Reach SD Linux (path A) and take the before record.
2. `BOOT=none scripts/jetson-uefi-deploy.sh <ip> build/kernel/slmos.bin`
   (backup, flush, on-disk check; no reboot).
3. Run 1 by hand: `ssh root@<ip> systemctl poweroff`, ping stops,
   `power_off`, at least 45 s, `power_on`, capture and `kernel status`.
4. The other runs: `boot_test(<sbc>, expect_pattern="slmos>", runs=<=3, timeout=120, output_dir=...)`.
5. Path A, `--restore <ip>`, `--check`, and back to SLM-OS as in step 9 of the
   test run.

### To test cold boots

A board whose power-on default is SD Linux (jetson-nano-1) has three ways to
boot SLM-OS repeatedly: `--session --no-reboot` for each run, which gives cold
boots and leaves the default boot alone; the boot-hook loop, which gives warm
reboots; and the BOOTAA64 procedure, which gives cold boots but changes the
default boot for the whole window.

**jetson-nano-1 cold series (#1539, cold boots, counts):** each run starts at
SD Linux and sets BootNext through the deploy script, then the board is
powered on cold. BootOrder and the board's `SLMOS.efi` are not changed.
`boot_test` can't drive it (its power cycle lands in SD Linux), so each run is
by hand:

1. Reach SD Linux and take the before record (`--check <ip>`).
2. `scripts/jetson-uefi-deploy.sh --session --no-reboot <ip> build/kernel/slmos.bin`
   (exit 0; the output ends `powering off (no reboot)`).
3. Wait for ping to stop, `power_read` (its `server_time` starts the off
   time), `power_off`, at least 45 s, `power_read` again, `power_on` (#1329).
4. Capture until `slmos>` (timeout 180 s; `L4TLauncher` or `login:` means the
   firmware booted SD Linux and the run failed), check `kernel status` and
   scan for `[ERROR]` lines.
5. Back to SD Linux: `power_cycle` from the running SLM-OS (or its `shutdown`,
   then `power_off`, at least 45 s, `power_on`), wait for SSH. `--check <ip>`
   shows BootNext consumed (no `efi: BootNext` line) and BootOrder as before.
6. Repeat 2-5 for each run; the series stops at the first failed boot. After
   the last: `--session-clear <ip>` and `--check`, as in step 9 of the test run.

On record (2026-12-17/18, #1539, two 3-boot series, builds `9f8d184f` and
`69a8255a`; [evidence](../evidence/1539-no-reboot/README.md)): 6 of 6 boots
reached `slmos>` about 40 s after `power_on`, after 57-61 s off, with the
firmware reporting `Boot-mode : Coldboot`, the `kernel status` sha matching
and no `[ERROR]` line. After each, BootNext was gone and BootOrder unchanged;
the final `--check` matched the before record.

**jetson-nano-1 loop (#1311, warm reboots):** a power cycle reaches SD Linux,
so a counted boot hook on SD Linux sets BootNext and reboots for each run.
BootOrder and the board's `SLMOS.efi` are not changed. Each SLM-OS boot follows
a warm reset from Linux, not a cold power-on (#1541), so the loop does not count
towards CLAUDE.md's 10 cold boots: say in the report that the boots were warm.

1. Reach SD Linux and take the before record.
2. `scripts/jetson-uefi-deploy.sh --session <ip> build/kernel/slmos.bin`;
   this boots run 1: capture it and check `kernel status`.
3. `power_cycle`, wait for SSH, then
   `ENTRY_LABEL="SLM-OS Session" scripts/jetson-uefi-loop.sh <ip> arm <N-1>`.
   The hook counts down and stops at 0, so N-1 covers run 2 and the N-2
   `boot_test` runs exactly (re-arming needs `disarm` first).
4. Run 2 by hand, because `boot_test` starts with a power cut and SD Linux is
   running: `ssh root@<ip> 'systemctl poweroff'`, wait for ping to stop, then
   `power_off`, at least 45 s, `power_on` (never `power_cycle` after an OS
   poweroff, #1329). The board boots SD Linux, the hook reboots it, and SLM-OS
   comes up: capture until `slmos>` (timeout 240 s) and check `kernel status`.
5. `boot_test(<sbc>, expect_pattern="slmos>", runs=<=2, timeout=240, output_dir=...)` until
   the remaining N-2 runs are done; each starts from a running SLM-OS. Each
   run is power-on, SD Linux, the hook's 15 s cancel window, the reboot and
   SLM-OS.
6. `scripts/jetson-uefi-loop.sh <ip> disarm` (it waits for SSH; if the board
   is at SLM-OS, `power_cycle` first). `disarm` also clears a BootNext an
   interrupted run left; `status` shows the hook and the boot variables. Do
   this on every path, a failed or stopped series included, and as soon as
   the board powers up: while the hook's count is above 0, each boot of SD
   Linux reboots into the test image unless `disarm` cancels it inside the
   15 s window. At 0, SD Linux stays up.
7. `--session-clear <ip>` and `--check`, as in step 9 of the test run.

**What has been run on the board.** Recorded runs of step 4's clean shutdown,
at least 45 s off and `power_on` are the D1 power add-on's cold boots on
jetson-nano-1 (2026-12-15, PR #1542,
[evidence](../evidence/d1-power/README.md)): 5 of 5 counted SLM-OS boots
reached `slmos>` after 47 to 60 s off. They booted the "SLM-OS Session" entry
from a BootNext set by hand, before the deploy script could do it (the cold
series above does that step with `--session --no-reboot` now, #1539), so the
hook was not part of them. The hook itself passed
9/9 on 2026-12-02 (three 3-run calls, 125-128 s per run) in the older recipe,
which went from `arm` straight to `boot_test`. No run on record has the armed
hook after a clean shutdown: the report says how run 2 went.

**When `disarm` gives up** (`not reachable over SSH`, exit 1, after 240 s),
look at the console: `serial_capture(<sbc>, timeout=20, tail=40)` and an empty
`serial_send`.

- **SLM-OS is up:** the hook ran first. `power_cycle`, and start `disarm` again
  at once. Each such pass lowers the count by one, and at 0 SD Linux stays up.
- **SD Linux is up (`login:`) but SSH doesn't answer:** it is past the hook's
  window, so it stays up. Run `disarm` once more. If that fails too, don't cut
  SD Linux's power: tell the owner and wait for the decision. If the run has to
  end first, release with `functional="unknown"` and name what is left: the
  boot hook, `SESSION.efi`, the "SLM-OS Session" entry, and their reverts
  (`disarm`, then `--session-clear <ip>`).
- **Nothing on the console:** the `power_read` check in step 3 of the test run
  tells powered off from hung. Powered off: `power_off`, at least 45 s,
  `power_on`, then `disarm`. Hung: SD Linux may be what hung, so ask the owner
  before cutting the power.

**After a failed run** the series is over: make no further `boot_test` call.
Find out which OS is up before the cleanup:
`scripts/jetson-uefi-loop.sh <ip> status` answers only from SD Linux, and
tries SSH once (5 s) without waiting for a boot. It can also answer inside the
hook's 15 s window, just before the reboot: if it prints `loop: ARMED,
remaining=` with a number above 0, run `disarm` at once, before anything else.
If it answers, don't cut SD Linux's power: go to step 6. If it does not answer,
capture the console for the diagnostics, then go to step 6.

**Remaining gap:** `boot_test` does not stop on a failure, so when a run leaves
the board in SD Linux, the next run in the same call still cuts SD Linux's
power. Hence `runs` of 2 or less on this board: a failure then costs at most
one unclean cut per call (`runs=1`: none). Report any such cut. A
stop-on-failure option in labctl's `boot_test` would close the gap (for the
owner to file on Embedded-Lab-Control).

Ask the owner before changing jetson-nano-1's BootOrder.

**Cold boots on a board whose default is SD Linux (the BOOTAA64 procedure).**
Not for a validation series: that runs on jetson-nano-2, or on jetson-nano-1
as the cold series above (CLAUDE.md, "Reliability Testing"), which leaves the
default boot alone.
Put the image where the firmware's own NVMe entry looks:
`scripts/jetson-uefi-deploy.sh --put <ip> build/kernel/slmos.bin EFI/BOOT/BOOTAA64.efi`.
Every power cycle then boots it. To return, reach SD Linux through the F11
boot manager ("UEFI SD Device"), delete the file with
`scripts/jetson-uefi-deploy.sh --rm <ip> EFI/BOOT/BOOTAA64.efi`, and check that
a power cycle reaches SD Linux. Never copy or delete it by hand: these were the
writes followed by hard power cycles in #1187. On jetson-nano-1 the boot
manager menu would list the NVMe entry first and "UEFI SD Device" second, as
BootOrder does; that order is read from the boot variables, not tried on that
board.

---

## Provisioning a board from scratch

jetson-nano-1 was rebuilt into this layout on 2026-11-03 (#1043), starting
from a USB Force Recovery flash. This is owner work: it reflashes QSPI and the
SD card, and step 3 flashes TF-A, which agents must not do (#976). The steps,
in order:

1. **Flash QSPI + microSD from the host.** Close the recovery strap
   (labctl `enter_recovery`), check that exactly one `0955:7523 APX` device is
   on the host's USB, then from an R36.4.4 BSP whose
   `bootloader/tos-optee_t234.img` is the patched TOS
   (`tools/tfa-patches/README.md`):
   `sudo ./flash.sh jetson-orin-nano-devkit-super mmcblk0p1` (about 20 min).
   Root SSH keys can be baked in beforehand at
   `rootfs/root/.ssh/authorized_keys`.
2. **Upgrade to R36.4.7 with apt.** R36.4.7 ships only as the JetPack 6.2.x
   OTA in the `r36.4` apt channel. `apt-get dist-upgrade` installs it, and the
   `nvidia-l4t-bootloader` postinst tries to stage the bootloader capsule. On
   jetson-nano-1 that reported "Trigger Capsule update is done" but staged
   nothing (it runs `fwupdtool install-blob` with its output discarded,
   while fwupd itself is being upgraded), so the first reboot stayed on
   UEFI 36.4.4. Staging it by hand
   works:
   ```bash
   mkdir -p /boot/efi/EFI/UpdateCapsule
   cp /opt/ota_package/t23x/TEGRA_BL_3767_super.Cap /boot/efi/EFI/UpdateCapsule/
   printf '\x07\x00\x00\x00\x04\x00\x00\x00\x00\x00\x00\x00' > /tmp/osind.bin
   dd if=/tmp/osind.bin of=/sys/firmware/efi/efivars/OsIndications-8be4df61-93ca-11d2-aa0d-00e098032b8c bs=12
   systemctl reboot
   ```
   A capsule updates the inactive bootloader slot and switches to it, so do it
   twice to put 36.4.7 on both slots (`nvbootctrl dump-slots-info`,
   `/sys/class/dmi/id/bios_version`).
3. **Put the patched BL31 back (owner only, #976).** The capsule installs
   NVIDIA's stock TOS. Re-enter recovery and run
   `sudo ./flash.sh -k A_secure-os jetson-orin-nano-devkit-super mmcblk0p1`,
   then the same with `B_secure-os`, power-cycling with the strap still closed
   between the two (the RCM cold boot at the end of a flash does not re-sample
   the strap). Once SLM-OS boots, `timdiag`'s `timer_handler_count` must
   advance in a default build.
4. **Make the microSD install the deploy host:** root SSH login with the lab
   host's key, its address in labctl, `efibootmgr` and `fsck.vfat`
   (`dosfstools`); `nvme` (`nvme-cli`) for the drive flush. Nothing from SLM-OS
   is installed on Linux.
5. **Make the NVMe:** `sgdisk -o -n 1:2048:-4G -c 1:APP -n 2:0:0 -t 2:EF00 -c 2:SLMOS-ESP /dev/nvme0n1`,
   `mkfs.vfat -F 32 -n SLMOS-ESP /dev/nvme0n1p2`, copy the running rootfs to
   `p1` (`rsync -aAXH --one-file-system`), then in the copy change every
   `root=/dev/mmcblk0p1` in `/boot/extlinux/extlinux.conf` to
   `root=/dev/nvme0n1p1` and mark the `/boot/efi` line in `/etc/fstab`
   `nofail`.
6. **Prove the ESP and entry before staging SLM-OS.** Copy
   `/boot/efi/EFI/BOOT/BOOTAA64.efi` (L4TLauncher) to `\EFI\SLMOS\SLMOS.efi`,
   create the entry with
   `efibootmgr -C -d /dev/nvme0n1 -p 2 -L "SLM-OS NVMe" -l '\EFI\SLMOS\SLMOS.efi'`
   (`-C` leaves BootOrder alone), boot it once with `efibootmgr -n`, and check
   that `findmnt -n -o SOURCE /` says `/dev/nvme0n1p1`. A power cycle must then
   return to the microSD. Also leave a copy at `\EFI\L4T\l4t.efi` for path B.
7. **Deploy SLM-OS and check.** `--check <ip>` before and after the first
   deploy must exit 0 with `esp: fsck clean`, the listing, no `BOOTAA64.efi`
   warning and the SLM-OS entries; on the first boot `kernel status` must show
   the build's sha. An `unsupported entry` line means the board did not boot
   through the EFI stub.

A board that also needs an "SLM-OS Direct" entry in its boot menu (as on
jetson-nano-2) gets a second `efibootmgr -C` for the same file. It must point
at `\EFI\SLMOS\SLMOS.efi` on the NVMe ESP, or the menu boots something the
deploy never updates: until 2026-11-07 jetson-nano-2's pointed at an April
2026 build on the SD card's L4T ESP, which stopped the board with a CBB "RAS
Uncorrectable Error in IOB".

After a Linux shutdown, jetson-nano-1 stayed off for every outlet-off time up
to 13 s and first came back at 14 s (measured 2026-11-03 in 1 s steps; the
USB-C cable made no difference). Its labctl power-cycle delay is 15 s. That is
the floor for a power cycle; the 45 s rule above still applies after an OS
poweroff.

---

## Troubleshooting

| Symptom | Likely cause and fix |
|---|---|
| Silent console, no ping, from power-on | `recovery_mode` binding asserted (USB Force Recovery), or a power-up too soon after an OS poweroff (#1329). See [`../lab-operations.md`](../lab-operations.md#jetson-silent-console-and-no-network-after-power-on) |
| Exit 5 `ESP_NOT_PRESENT` | udev had not created the ESP link yet (#1328). Retry once after 10 s; a second exit 5 is a missing disk or partition table |
| `fsck.vfat -n reports errors` | A dirty FAT. Don't repair it; stop and report it (the FAT-hygiene history is #1187) |
| L4TLauncher / Linux boots instead of SLM-OS | BootNext not set (the deploy script failed), or the image on the ESP is not a PE file |
| `reloc: ABORT ...` then Linux boots | The stub's relocation check refused the copy; the line names the reason ([`../jetson-bringup.md`](../jetson-bringup.md#how-the-hand-off-works)) |
| `kernel status` shows another sha | The firmware booted a different image: check BootNext and the session entry with `--check` |
| `unsupported entry: Jetson boots UEFI-direct only (boot source: ...); halting` after the banner | The image was not started by UEFI through the EFI stub (a kexec, or `slmos.elf` from another loader). Deploy `slmos.bin` with the script. The board stays halted, watchdog off, until power-cycled |
| Board boots SLM-OS on every power cycle | Expected on jetson-nano-2. Elsewhere a `BOOTAA64.efi` reached the NVMe ESP or BootOrder changed: reach SD Linux through the boot manager (path A) and fix it with `--rm` or `efibootmgr` |
| F11 menu never opens, or `Enter` boots SLM-OS | A missed window or a lost `Down`: new tokens and another power cycle ([path A](#ways-back-to-sd-linux)) |
| SD Linux does not come up (no SSH, silent console after the firmware) | Path B: UEFI Shell, `FS3:\EFI\L4T\l4t.efi`, then repair `mmcblk0p1` from the NVMe rootfs |
| Network, telnet and serial shell all stop with power on | CPU 0 wedged with IRQs masked (#1093). See [`../jetson-bringup.md`](../jetson-bringup.md#troubleshooting) and the other bring-up messages there |

---

*Created: 3 November 2026*
*Last updated: 17 December 2026 (D2 batch 11c: board policy wording, what to do
when `disarm` gives up, the hook's 15 s window, jetson-nano-1's end state,
powered off or hung, the recorded jetson-nano-1 cold boots)*
*Updated: 8 December 2026 — split into this operator guide (docs refresh D2
batch 5); bring-up reference moved to `docs/jetson-bringup.md`, GPU program
checks to `docs/design/slm-gpu-program.md`; 4 GiB ESP as the standard layout;
skill procedure, exit codes, #1328/#1329 rules and per-board boot entries
checked against the live boards*
