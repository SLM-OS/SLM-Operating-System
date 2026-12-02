---
name: deploy-and-test
description: Build SLM-OS, deploy it to a lab board through labctl (Pi 5 via SDWire, Jetson UEFI-direct via the NVMe ESP from SD Linux), boot to the shell, run shell commands, and report. Use when the user says "deploy", "test on hardware", "flash and boot", "check on pi-5-N / jetson-nano-N", "boot test N times", or invokes /deploy-and-test.
argument-hint: "<sbc-name> [build flags, e.g. AI_SCHED=ON] [--runs N] [--cmd \"<shell cmd>\" ...] [--keep] [--session] [--kexec]"
---

# Deploy and Test (SLM-OS)

Build, deploy, boot, run shell commands and report, on one lab board. Adapted from
the labctl example (`~/projects/Embedded-Lab-Control/skills/deploy-and-test.md`)
with the SLM-OS rules from CLAUDE.md and memory added.

**Hard rules (CLAUDE.md "labctl Is the Only Hardware Interface"):**
- Use the labctl MCP tools only, never the labctl CLI.
- Never `mount`, never touch `/dev/sd*`, no `nc` / `picocom`, never stop or restart ser2net.
- The one non-labctl step is the Jetson deploy: ssh/scp to the board's SD Linux, through `scripts/jetson-uefi-deploy.sh` (or, deprecated, `slmos-kexec`). The ESP is written only by that script, never by hand: it is what flushes the drive cache and checks the write on disk (#1187).
- If labctl misbehaves, record the defect. If it blocks the run, stop and tell the user rather than working around it.

**Destructive tools** (`sdwire_update`, `power_cycle`, `power_off`, `serial_send`, `boot_test`):
- The first call returns `status: confirmation_required` with a `confirm_token`.
- Check the plan, then repeat the call with identical arguments plus the token. The token is single-use and lasts 120 s.
- In the steps below, "call X" means both calls.

**Announce waits.** Before any call that leaves the user waiting more than 5 s (builds, boot captures, long `serial_send`), say what is running and roughly how long.

## Step 0: Resolve the run

From `$ARGUMENTS` and the request, work out the following. Ask only if the target board is unknown.

| Item | Pi 5 (`pi-5-1`, `pi-5-2`) | Jetson (`jetson-nano-1`, `jetson-nano-2`) |
|---|---|---|
| Build | `make kernel PLATFORM=RASPI5 <flags>` | `make kernel PLATFORM=JETSON_ORIN_NANO <flags>` |
| Artifact | `build/kernel/slmos.bin` | `build/kernel/slmos.bin` (PE image; `slmos.elf` only for `--kexec`) |
| Deploy | `sdwire_update`, partition 1 | from SD Linux: `scripts/jetson-uefi-deploy.sh` writes `\EFI\SLMOS\SLMOS.efi` on the NVMe ESP (previous image kept as `SLMOS.efi.prev`), sets BootNext and reboots |
| Shell prompt | `slmos>` | `slmos>` |
| Boot to prompt | ~15 s | `slmos>` ~35 s after `power_cycle` returns (jetson-nano-2, 2026-12-02); reaching SD Linux first: ~65 s on jetson-nano-1 (cold boot falls through to it), ~55 s on jetson-nano-2 (F11 boot manager, Step 2J.1) |

- Flags are whatever the change needs: `AI_SCHED=ON`, `EVICTION_MODELS=ON`, `JETSON_HW_TICK=OFF`, and so on.
- Always run `make kernel-clean` first when switching platform or flags.
- `--keep` leaves the new kernel installed. The default is to restore the board's previous kernel and power state at the end (Step 5).
- `--session` (Jetson): boot the image once from `\EFI\SLMOS\SESSION.efi` through its own boot entry, leaving the board's default `SLMOS.efi` untouched (Step 2J.3). Use it when the default image belongs to someone else or must not change; it can't be used with `--runs` on jetson-nano-2, whose power cycles boot the default image.
- `--kexec` (Jetson, **deprecated**, removed in kexec-sunset Phase 3, #1252): only when the run needs the kexec boot path itself (for example a kexec-only issue labelled `kexec-sunset`). Use the "Jetson (deprecated): Linux, then kexec" steps.
- **Rebase check.** If the result will be reported as "hardware-verified" for shared infrastructure, `git log HEAD..origin/main` must be empty first. A self-contained check on an un-rebased branch is fine; say which it was.
- Board IPs and other lab config live in labctl; don't hard-code them here or in memory. For a Jetson, read the address from the labctl MCP resource `lab://sbcs` (it lists each SBC's IP; SD Linux answers on the primary IP).

What each Jetson boots, as set up (check it in Step 1b; don't trust this table over the board):

| Board | Plain `power_cycle` boots | BootOrder | SD Linux is reached by |
|---|---|---|---|
| jetson-nano-1 | SD Linux (fall-through) | `0008,0001,...` (as-found) | `power_cycle`, then ssh |
| jetson-nano-2 | UEFI-direct SLM-OS, `\EFI\SLMOS\SLMOS.efi` through `0009` "SLM-OS Direct" (since 2026-11-30, #25) | `0009,0001,...` | F11 boot manager over serial (Step 2J.1) |

## Step 1: Build

1. Run the build in the background; Jetson builds can exceed the 10-minute Bash limit. In a non-login shell put `/opt/arm-gnu-toolchain/bin` and `~/.cargo/bin` on `PATH` first, or the build stops at `cargo: not found`.
2. On failure, show the last 30 lines and stop. No board is claimed yet.
3. Record the artifact's sha256, the first 16 hex digits, for the report. Note the build banner too: the boot prints `SLM-OS v<x> build <stamp> (<short sha>)`, which tells which image the firmware loaded.

Pi 5 deploys need no copy: `build/kernel` is inside the MCP server's `mcp.allowed_read_paths`, so pass the absolute path. Run `list_images` if that ever changes.

## Step 1b: Verify live state, then claim

Before trusting any docs (CLAUDE.md "Verify live board state first"):

1. **Health:** `run_health_check(sbc_name)` reports power, ping and serial. Note the **starting power state**; Step 5 restores it.
2. **Claims:** `list_claims`. If another agent holds the board, report who and stop. `request_sbc_release` may be used; don't force anything.
3. **Bindings:** `bindings_list(sbc_name)`, then `actuation_status` for each binding. A Jetson `recovery_mode` binding left `asserted` holds the board in USB Force Recovery: silent console, no network. Fix that, or report it, before going further.
4. **Claim:** `claim_sbc(sbc_name, duration_minutes, reason="deploy-and-test: <what>", agent_name="claude-code", context={branch, issue})`. About 30 min covers a single run; for `--runs N`, use roughly N × 2 min on Pi 5 or N × 3 min on Jetson, plus 10. For a long Jetson session, `hold="session"`.
5. **Renew** with `renew_sbc_claim` before any long gap.
6. **Jetson boot state** (once SD Linux is up, Step 2J.1): run `scripts/jetson-uefi-deploy.sh --check <ip>` and keep its output as the **before** record. It checks the ESP (`fsck.vfat -n`, caches dropped, fresh read-only mount) and prints every file in `\EFI\SLMOS` with size and sha256 (`SLMOS.efi`, a leftover `SLMOS.efi.prev` or `SLMOS.efi.none`, a `SESSION.efi`), warns if `\EFI\BOOT\BOOTAA64.efi` is present, and prints BootCurrent, BootNext, BootOrder and the `SLM-OS` entries. Stop and ask if:
   - fsck reports errors (don't repair it yourself; that is #1187 territory, report it);
   - `SLMOS.efi.prev` or `SLMOS.efi.none` is already there: an earlier run never restored, and the backup may be the board's real original;
   - BootNext is set: the next boot would go wherever it points, not where this run expects;
   - BootOrder differs from the table in Step 0, or `BOOTAA64.efi` is present: the board does not boot what this skill assumes;
   - an "SLM-OS Session" entry or `SESSION.efi` is left over (clear it with `--session-clear` if the user agrees).

   The power-on default is part of the record: it is what BootOrder says (`0009` first: SLM-OS; `0008`/`0001` first with no `BOOTAA64.efi`: SD Linux).

## Step 2: Deploy

### Pi 5 (SDWire)

1. **Check the card:** run `sdwire_info(sbc_name)`. An SLM-OS card has a single FAT partition labelled `SLMOS`. Pi OS cards are multi-partition, and pi-5-1 has carried both. If the layout is not what the run expects, stop and ask.
2. **Find the kernel name(s):** `sdwire_cat(sbc_name, 1, "config.txt")`.
   - If it sets `kernel=<name>`, deploy to that name only.
   - If there is no `kernel=` line, deploy to both `kernel_2712.img` and `kernel8.img`. The firmware loads `kernel_2712.img`, and a stale copy under either name can keep booting silently.
3. **Check for a leftover backup:** `sdwire_ls(sbc_name, 1)`.
   - If any `<kernel>.prev` already exists, an earlier run never restored. That file may be the board's real original kernel, and this deploy would overwrite it.
   - Stop and ask whether to restore it first (Step 5) or treat the current kernel as the one to keep.
   - Note which of the kernel names from Step 2 exist on the card; Step 5 needs that list.
4. **Deploy and back up in one call.** Copies run first, then renames. For each kernel name:
   - **If it exists on the card:** copy `"<abs path>/build/kernel/slmos.bin:<kernel>.new"`, then rename `"<kernel>:<kernel>.prev"` and `"<kernel>.new:<kernel>"`.
   - **If it doesn't exist:** copy straight to `"<abs path>/build/kernel/slmos.bin:<kernel>"`, with no renames. Step 5 deletes it.

   For example, with a single existing name:
   ```
   sdwire_update(sbc_name, partition=1,
     copies=["<abs path>/build/kernel/slmos.bin:<kernel>.new"],
     renames=["<kernel>:<kernel>.prev", "<kernel>.new:<kernel>"],
     reboot=true)
   ```
   `reboot=true` power-cycles the board when done, which also powers on a board that started off.
5. **If the result says `Not power cycled: ...`,** the claim was lost: report it and stop.

### Jetson (UEFI-direct, default)

SLM-OS boots from `\EFI\SLMOS\SLMOS.efi` on the NVMe `SLMOS-ESP`, which only SD Linux can write. Guide: `docs/deploy/jetson-uefi-direct.md`.

**2J.1 Reach SD Linux.** If the board is already at its SD Linux (ssh answers and `findmnt -n -o SOURCE /` is `/dev/mmcblk0p1`), skip this.
- **jetson-nano-1:** `power_cycle(sbc_name)`, then wait for ssh in Bash (an `until ssh -o BatchMode=yes -o ConnectTimeout=5 root@<ip> true` loop, at most ~200 s; about 65 s).
- **jetson-nano-2:** a plain `power_cycle` boots UEFI-direct SLM-OS, so go through the UEFI boot manager (`docs/deploy/jetson-uefi-direct.md`, "Ways back to SD Linux", path A). The firmware waits only 5 s for F11, and the menu also times out, while a confirmation round trip is slower than that, so get every token first:
  1. Get confirmations for, in this order: `power_cycle(sbc_name)`; call A `serial_send(sbc_name, keys=["F11","F11","F11","F11","F11"], capture_timeout=8, capture_until="UEFI SD Device")`; call B `serial_send(sbc_name, keys=["Down","Enter"], capture_timeout=5)`. All three must be used within 120 s of call A's token.
  2. Confirm the `power_cycle`.
  3. `serial_capture(sbc_name, timeout=60, until_pattern="Boot Manager", tail=1)`: the firmware prints `F11   to enter Boot Manager Menu.` about 18 s after `power_cycle` returns.
  4. Confirm call A at once. Its capture shows the menu ("Please select boot device:", `SLM-OS Direct` first, `UEFI SD Device` second). The first F11 opens the menu; the remaining F11s leave the highlight on the first entry (verified on jetson-nano-2, 2026-12-02; see the deploy guide for the count).
  5. Confirm call B. Its capture must show `L4TLauncher: Attempting Direct Boot`; that is SD Linux starting.
  6. Wait for ssh in Bash, as for jetson-nano-1 (about 25 s after call B).

  If call A's capture shows SLM-OS boot lines instead of the menu, the window was missed: the board is booting SLM-OS. Start again from 1 (new tokens).

**2J.2 Record the before state.** Step 1b.6 (`--check`), if not done yet.

**2J.3 Deploy** with one Bash call (it waits for ssh itself, up to 240 s):
```
scripts/jetson-uefi-deploy.sh <ip> build/kernel/slmos.bin
```
The script runs one ESP transaction: `fsck.vfat -n` (refuses a dirty FAT), copies the image to `SLMOS.new`, renames `SLMOS.efi` to `SLMOS.efi.prev` and `SLMOS.new` to `SLMOS.efi`, unmounts, flushes the drive's write cache, drops the caches, runs `fsck.vfat -n` again and checks every file's sha256 from a fresh read-only mount. Only then does it set BootNext to "SLM-OS NVMe" and run `systemctl reboot` (a clean reboot). Check its output:
- `esp: EFI/SLMOS/SLMOS.efi sha256=<12 hex>` must match Step 1's hash.
- **Exit 3, `PREV_EXISTS`:** an earlier run left a backup. Stop and ask, as for Pi 5. If the user says the earlier run was a deliberate `--keep`, rerun with `PREV=replace` (the current image becomes the backup) or clear it first with `--clear-prev`.
- **`NO_ORIGINAL`:** the ESP had no `SLMOS.efi`; an empty `SLMOS.efi.none` marks that, and Step 5's `--restore` deletes the new image instead.
- **Any other non-zero exit:** the board was not rebooted and nothing points at a half-written image. Report the output and go to Step 5 (restore and release).

Variants:
- **`--session`:** `scripts/jetson-uefi-deploy.sh --session <ip> build/kernel/slmos.bin` writes `\EFI\SLMOS\SESSION.efi`, creates the boot entry "SLM-OS Session" if it is missing (outside BootOrder), sets BootNext to it and reboots. `SLMOS.efi` and any backup are untouched. After the boot, a plain power cycle goes back to the board's default.
- **`--runs N` on jetson-nano-2:** `BOOT=none scripts/jetson-uefi-deploy.sh <ip> build/kernel/slmos.bin` (same backup and checks, no BootNext, no reboot), then see "Boot reliability mode".

**2J.4** Go to Step 3 at once: the reboot is already under way.

### Jetson (deprecated): Linux, then kexec

**Deprecated** (kexec sunset, #1252; removed in Phase 3). Use only with `--kexec`. jetson-nano-2's `slmos-kexec`, `/root/slmos.elf` and `.prev` handling are unchanged.

1. **Get Linux up** as in Step 2J.1.
2. **Copy, sync and kexec** with one Bash script. Keep it in the scratchpad, not the repo. It should:
   - wait for ssh;
   - back up the board's current kernel, and stop the script on any problem. `/root/slmos.elf` is the default kernel `slmos-kexec` boots, and other sessions rely on it:
     ```
     ssh root@<ip> 'if [ -e /root/slmos.elf.prev ]; then echo PREV_EXISTS; exit 3; fi
                    if [ -e /root/slmos.elf ]; then cp -p /root/slmos.elf /root/slmos.elf.prev
                    else echo NO_ORIGINAL; fi; sync' || exit 1
     ```
     - `PREV_EXISTS` (exit 3): an earlier run left a backup. Stop and ask, as for Pi 5; if the user says the earlier run was a deliberate `--keep`, the backup can be deleted.
     - `NO_ORIGINAL`: the board had no kernel there. Note it for Step 5, which then deletes the new file instead of restoring;
   - `scp` the ELF to `root@<ip>:/root/slmos.elf`;
   - run `ssh root@<ip> 'sync; sha256sum /root/slmos.elf'`, and compare the hash with Step 1. On a mismatch, stop before the kexec;
   - start `setsid nohup slmos-kexec /root/slmos.elf > /tmp/slmos-kexec.log 2>&1 < /dev/null &` over ssh, with `-o ServerAliveInterval=2 -o ServerAliveCountMax=2`, and give up on the ssh session after about 60 s.

   An ssh "server not responding" message at the end is expected: kexec has dropped Linux. Notes:
   - The `sync` is mandatory. Without it, a later hard power-cycle loses the write and the board boots the last-synced kernel.
   - Plain `slmos-kexec` preserves the MNIST and sched-MLP GPU channels. Add `--no-helper` only when the run needs the eviction producer alone.
   - Boot to prompt: ~60 s Linux, then ~60 s kexec to shell.

## Step 3: Boot and capture

1. Wait for the shell: `serial_capture(sbc_name, timeout=<90 Pi 5 | 120 Jetson>, until_pattern="slmos>|PANIC|panic|Unhandled Exception", tail=40)`. On Jetson UEFI-direct, to confirm the image, first `serial_capture(sbc_name, timeout=90, until_pattern="SLM-OS v[0-9.]+ build", tail=2)`: the banner's short sha must be the build's.
2. **On a timeout or panic,** report the last captured lines, mark the run FAIL, and go to Step 5. On Jetson, a capture that shows `L4TLauncher` or a Linux login instead means the firmware skipped the image (see the deploy guide's Troubleshooting: `reloc: ABORT`, not a PE file, BootNext not set).
3. **Scan the capture for problems:**
   - errors: `[ERROR]`, `[FAIL]`, `panic`, `fault`, `exception`, `Synchronous`, `Unhandled Exception in EL3`;
   - warnings: `[WARN]`, `warning`.

   Expected noise to ignore:
   - `[TELNETD] autostart: net_init failed` on Pi 5 without a network;
   - `cdc_ecm: network connection down` on Jetson.

## Step 4: Run shell commands

For each requested command:
```
serial_send(sbc_name, data="<cmd>", capture_until="slmos>", capture_timeout=<s>)
```

- **Always set `capture_until`** to a literal `slmos>`, not `&gt;`. Without it the call blocks for the whole timeout.
- For commands whose output ends with a known line (for example, a bench footer), match that line instead.
- **Garbled first characters** of the echoed command are a known cosmetic labctl issue.
- **On Jetson, output can slip to the next send.** Right after boot, the first command's output sometimes arrives with the following send. If a reply is empty or belongs to the previous command, send it again.
- **Bench timeouts:** give `bench sched-policy` up to 90 s and set `capture_until` to its last line, `no winning policy`.
- **Network checks** on a Jetson UEFI-direct boot: see "Networking smoke mode" if this branch has it, or `docs/networking.md`.

## Step 5: Restore, release, report

**Restore** unless `--keep` was given or the user asked to leave the new kernel installed:
- **Pi 5:** one `sdwire_update(sbc_name, 1, ..., reboot=<started on>)` call. It powers the board off before switching the card, so no separate `power_off` is needed, and `reboot=false` leaves the board off.
  - For each name that existed before the deploy: rename `"<kernel>:<kernel>.test"` and `"<kernel>.prev:<kernel>"`, then delete `"<kernel>.test"`.
  - For each name the deploy created: delete `"<kernel>"`.

  This leaves the card exactly as found. Example with one existing name: `renames=["<kernel>:<kernel>.test", "<kernel>.prev:<kernel>"], deletes=["<kernel>.test"]`.
- **Jetson (UEFI-direct):**
  1. Reach SD Linux (Step 2J.1).
  2. Put the previous image back: `scripts/jetson-uefi-deploy.sh --restore <ip>` (renames `SLMOS.efi.prev` over `SLMOS.efi`, or after `NO_ORIGINAL` deletes the new image and the marker; same flush and on-disk checks; no reboot). After `--session`, run `scripts/jetson-uefi-deploy.sh --session-clear <ip>` instead (deletes `SESSION.efi` and the "SLM-OS Session" entry).
  3. Record the **after** state: `scripts/jetson-uefi-deploy.sh --check <ip> <sha256 of SLMOS.efi from the before record>`. It exits non-zero on a mismatch. Put the before and after `\EFI\SLMOS` listings and boot variables side by side in the report; they must be identical (BootCurrent aside).
  4. Leave the power state as found: started off → `power_off` (safe: the script has flushed the drive cache); started at SLM-OS on jetson-nano-2 → `power_cycle` (boots the restored default); started at SD Linux → leave it there.
- **Jetson (deprecated kexec, `--kexec`):** the deploy replaced `/root/slmos.elf` on the board's disk, so put it back:
  1. Reach SD Linux as in Step 2J.1.
  2. Restore the file:
     - **After a backup:** `ssh root@<ip> 'mv /root/slmos.elf.prev /root/slmos.elf && sync; sha256sum /root/slmos.elf'`.
     - **After `NO_ORIGINAL`:** `ssh root@<ip> 'rm -f /root/slmos.elf && sync'`.

  The board is then left at Linux with `/root/slmos.elf` as it was found. If it started off, call `power_off` after the restore.

**With `--keep`:** the new kernel stays installed. Clear the backup, or the next run's leftover-backup check stops on it.
- **Pi 5:** to clear it, run one `sdwire_update(sbc_name, 1, deletes=["<kernel>.prev", ...], reboot=<started on>)`, listing each `.prev` the deploy made. To keep the backups instead, list them in the report.
- **Jetson (UEFI-direct):** from SD Linux, `scripts/jetson-uefi-deploy.sh --clear-prev <ip>`; or leave the board at the SLM-OS shell, and the report must then say that `SLMOS.efi.prev` still needs clearing or restoring. With `--session`, `--keep` means leaving `SESSION.efi` and its entry; say so in the report.
- **Jetson (deprecated kexec):** to clear it, run `ssh root@<ip> 'rm -f /root/slmos.elf.prev && sync'` once Linux is up. Or leave the board at the SLM-OS shell; the report must then say that `/root/slmos.elf.prev` still needs deleting or restoring.

**Release on every path,** including failures and early stops: `release_sbc(sbc_name)`.

**Report:**
```
Deploy & Test: <sbc>  (<branch> @ <short sha>, rebased: yes/no)
-----------------------------------------------------------------
Build:   make kernel PLATFORM=<P> <flags> ... OK  (sha <16 hex>)
Deploy:  <how> ... OK
Boot:    'slmos>' after <N> s ... PASS | FAIL (<last lines>)  [banner (<short sha>)]
Command: <cmd>
         <relevant output lines>
Errors:  <lines> | none
Board:   <restored to previous kernel, off/on | left on new kernel (--keep) | Jetson at Linux, kernel restored>
State:   <Jetson: before/after --check listings and boot variables, identical | differences>
```
Post hardware results on the GitHub issue being worked on, if there is one.

## Boot reliability mode (`--runs N`)

CLAUDE.md asks for at least 10 runs. `boot_test` takes at most 3 runs per call in this lab (CLAUDE.md, labctl serializes calls): repeat the call until N runs are done, and sum the results.

- **Pi 5:** first do the Step 2 deploy with the backup renames and `reboot=false`. Then:
  ```
  boot_test(sbc_name, expect_pattern="slmos>", runs=<≤3>, timeout=90)
  ```
  Leave out `image` and `dest`: the kernel is already on the card, and passing them makes `boot_test` overwrite it with no backup. If the result starts with `Stopped:`, report the run as incomplete, not as a pass rate.
- **jetson-nano-2:** every power cycle boots `SLMOS.efi`, so `boot_test` works directly.
  - **Once, before run 1:** Steps 2J.1-2J.2, then `BOOT=none scripts/jetson-uefi-deploy.sh <ip> build/kernel/slmos.bin` (backup, flush, on-disk check; no reboot).
  - **Runs:** `boot_test(sbc_name, expect_pattern="slmos>", runs=<≤3>, timeout=120)`, leaving out `image` and `dest`.
  - **Once, after the last run:** Step 5.
- **jetson-nano-1:** a power cycle reaches SD Linux, so each run needs BootNext set from Linux first, or a board configuration change that needs the user's approval (#1311). Until a per-run mechanism exists, loop by hand: deploy once (Step 2J.3, which boots run 1), then for each further run `power_cycle`, wait for ssh, `ssh root@<ip> 'efibootmgr --bootnext <SLM-OS NVMe entry> && systemctl reboot'`, capture (Step 3). Step 5 after the last run.
- **`--kexec` (deprecated):** `boot_test` can't kexec, so loop by hand.
  - **Once, before run 1:** do the kexec Step 2's backup, `scp` and `sync`.
  - **Each run:** reach Linux as in Step 2J.1, start `slmos-kexec /root/slmos.elf` the same detached way, then capture (Step 3). Don't repeat the backup: from run 2 on, `/root/slmos.elf.prev` exists and the check would stop the run.
  - **Once, after the last run:** Step 5.

Either way, report pass/fail with the failure pattern, for example "3/10 failed, all stalled after `[GA10B-P6]`". Then do Step 5.
