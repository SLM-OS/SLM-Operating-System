---
name: deploy-and-test
description: Build SLM-OS, deploy it to a lab board through labctl (Pi 5 via SDWire, Jetson UEFI-direct via the NVMe ESP from SD Linux), boot to the shell, run shell commands, and report. Use when the user says "deploy", "test on hardware", "flash and boot", "check on pi-5-N / jetson-nano-N", "boot test N times", or invokes /deploy-and-test.
argument-hint: "<sbc-name> [build flags, e.g. AI_SCHED=ON] [--runs N] [--cmd \"<shell cmd>\" ...] [--keep] [--replace-default] [--net-smoke] [--kexec]"
---

# Deploy and Test (SLM-OS)

Build, deploy, boot, run shell commands and report, on one lab board. Adapted from
the labctl example (`~/projects/Embedded-Lab-Control/skills/deploy-and-test.md`)
with the SLM-OS rules from CLAUDE.md and memory added.

**Hard rules (CLAUDE.md "labctl Is the Only Hardware Interface"):**
- Use the labctl MCP tools only, never the labctl CLI.
- Never `mount`, never touch `/dev/sd*`, no `nc` / `picocom`, never stop or restart ser2net.
- The one non-labctl step is the Jetson deploy: ssh/scp to the board's SD Linux. ESP writes and boot-variable changes (BootNext, boot entries) go only through `scripts/jetson-uefi-deploy.sh`, never by hand: the script flushes the drive cache and checks every write on disk (#1187). Other ssh use is read-only (waiting for ssh, `findmnt`) or a clean `systemctl poweroff`. The deprecated `--kexec` path keeps its own ssh steps.
- If labctl misbehaves, record the defect. If it blocks the run, stop and tell the user rather than working around it.
- **Jetson: after any OS-initiated poweroff, never `power_cycle`** (#1329). Once the OS has shut down (SD Linux `systemctl poweroff`, or an SLM-OS poweroff), wait for ping to stop, then call `power_off(sbc_name)`, wait **at least 45 s**, then `power_on(sbc_name)`. jetson-nano-2 came up silent (no firmware output, no ping) after `systemctl poweroff` and a 15 s `power_cycle` twice on 2026-12-02 and once in the kexec-sunset Phase 2 run (2026-12-03), and once after a 3 s `power_off`/`power_on`. Every silent board came back with 45 s or more off. A 10-per-arm trial on 2026-12-03 had 15 s cycles boot 10/10, so the cause is not established and 45 s is a margin, not a measured threshold. `power_cycle` from a running SLM-OS (no OS poweroff before it) is unaffected: 0 silent boots in about 35 such cycles, `boot_test` included.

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
| Deploy | `sdwire_update`, partition 1 | from SD Linux, `scripts/jetson-uefi-deploy.sh`: by default a one-shot **session image** (`\EFI\SLMOS\SESSION.efi`, booted once with BootNext; the board's default image untouched). `--runs` on jetson-nano-2, `--keep` and `--replace-default` replace `\EFI\SLMOS\SLMOS.efi` and keep the old one as `SLMOS.efi.prev` |
| Shell prompt | `slmos>` | `slmos>` |
| Boot to prompt | ~15 s | measured on jetson-nano-2 (2026-12-02): banner ~40 s after the script's reboot, `slmos>` a few s later; plain `power_cycle` to `slmos>` ~35-40 s. Reaching SD Linux first: ~65 s on jetson-nano-1 (cold boot falls through to it), ~45-55 s on jetson-nano-2 (F11 boot manager, Step 2J.1; ~1.5 min more per missed F11 window) |

- Flags are whatever the change needs: `AI_SCHED=ON`, `EVICTION_MODELS=ON`, `JETSON_HW_TICK=OFF`, `NET_SSHD=ON` (the default build has no SSH daemon and no `adduser`), and so on.
- Always run `make kernel-clean` first when switching platform or flags.
- `--keep` leaves the new kernel installed. The default is to restore the board's previous kernel and power state at the end (Step 5). On jetson-nano-2, `--keep` makes the new image the board's power-on default for every later user: say so in the report.
- `--replace-default` (Jetson): deploy over `SLMOS.efi` (with backup) for a single run too, for example to test the "SLM-OS Direct" entry itself. Not needed otherwise; the session image boots the same file contents.
- `--net-smoke` (Jetson UEFI-direct): run the networking smoke test after boot (section at the end).
- `--kexec` (Jetson, **deprecated**, removed in kexec-sunset Phase 3, #1252): only when the run needs the kexec boot path itself (for example a kexec-only issue labelled `kexec-sunset`). Use the "Jetson (deprecated): Linux, then kexec" steps.
- **Results are path-specific.** GPU, network and camera results after a UEFI-direct boot come from SLM-OS's own cold bring-up at UEFI clocks; kexec-era numbers were measured on inherited Linux state. Say which path a number came from.
- **Rebase check.** If the result will be reported as "hardware-verified" for shared infrastructure, `git log HEAD..origin/main` must be empty first. A self-contained check on an un-rebased branch is fine; say which it was.
- Board IPs and other lab config live in labctl; don't hard-code them here or in memory. For a Jetson, read the address from the labctl MCP resource `lab://sbcs` (it lists each SBC's IP; SD Linux answers on the primary IP).

What each Jetson boots, as set up (check it in Step 1b; don't trust this table over the board). "SLM-OS NVMe" (outside BootOrder, the deploy's BootNext target) and "SLM-OS Direct" (`0009`) are two entries for the same file, `\EFI\SLMOS\SLMOS.efi` on the NVMe ESP:

| Board | Plain `power_cycle` boots | BootOrder (as set up) | SD Linux is reached by |
|---|---|---|---|
| jetson-nano-1 | SD Linux (fall-through) | "SLM-OS Direct" not first (`docs/deploy/jetson-uefi-direct.md`, as-found order) | `power_cycle`, then ssh |
| jetson-nano-2 | UEFI-direct SLM-OS through `0009` "SLM-OS Direct" (since 2026-11-30, #25) | `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006` | F11 boot manager over serial (Step 2J.1) |

## Step 1: Build

1. Run the build in the background; Jetson builds can exceed the 10-minute Bash limit. In a non-login shell put `/opt/arm-gnu-toolchain/bin` and `~/.cargo/bin` on `PATH` first, or the build stops at `cargo: not found`.
2. On failure, show the last 30 lines and stop. No board is claimed yet.
3. Record the artifact's sha256 (the first 16 hex digits, for the report; the deploy script prints 16 too) and the build's short git sha: after boot, `kernel status` prints `running kernel: SLM-OS <v> (build <stamp>, sha <short sha>)`, which tells which image the firmware loaded.

Pi 5 deploys need no copy: `build/kernel` is inside the MCP server's `mcp.allowed_read_paths`, so pass the absolute path. Run `list_images` if that ever changes.

## Step 1b: Verify live state, then claim

Before trusting any docs (CLAUDE.md "Verify live board state first"):

1. **Health:** `run_health_check(sbc_name)` reports power, ping and serial. Note the **starting power state**; Step 5 restores it.
2. **Claims:** `list_claims`. If another agent holds the board, report who and stop. `request_sbc_release` may be used; don't force anything.
3. **Bindings:** `bindings_list(sbc_name)`, then `actuation_status` for each binding. A Jetson `recovery_mode` binding left `asserted` holds the board in USB Force Recovery: silent console, no network. Fix that, or report it, before going further.
4. **Claim:** `claim_sbc(sbc_name, ..., reason="deploy-and-test: <what>", agent_name="claude-code", context={branch, issue})`. Pi 5: about 30 min for a single run, N × 2 min + 10 for `--runs N`. Jetson: `hold="session"` (a single run reaches SD Linux twice, and each missed F11 window adds ~1.5 min), released in Step 5.
5. **Renew** a fixed claim with `renew_sbc_claim` before any long gap.
6. **Jetson: what is running now.** If the board is on: SD Linux if ssh answers on the primary IP and `findmnt -n -o SOURCE /` is `/dev/mmcblk0p1`; otherwise `serial_send(sbc_name, data="kernel status", capture_until="running kernel", capture_timeout=10)` shows a running SLM-OS and which build. Record it (off / SD Linux / SLM-OS `<sha>` / unknown): Step 5 returns the board to it.
7. **Jetson boot state** (once SD Linux is up, Step 2J.1): run `scripts/jetson-uefi-deploy.sh --check <ip>` and keep its output as the **before** record. It checks the ESP (`fsck.vfat -n`, caches dropped, fresh read-only mount) and prints every file in `\EFI\SLMOS` with size and sha256 (`SLMOS.efi`, a leftover `SLMOS.efi.prev` or `SLMOS.efi.none`, a `SESSION.efi`), warns if `\EFI\BOOT\BOOTAA64.efi` is present, and prints BootCurrent, BootNext, BootOrder and the `SLM-OS` entries. The power-on default is what BootOrder says (`0009` first: SLM-OS; `0008`/`0001` first and no `BOOTAA64.efi`: SD Linux). Stop and ask if:
   - fsck reports errors (don't repair it; report it on #1187). Exit 5, `ESP_NOT_PRESENT` ("ESP device not present"), is not that: right after SD Linux boots, udev may not have created `/dev/disk/by-partlabel/SLMOS-ESP` yet, and the script already waited 30 s for it (#1328). Run the same command once more after 10 s; if it exits 5 again, stop and report it (the NVMe or its partition table is missing), not on #1187;
   - `SLMOS.efi.prev` or `SLMOS.efi.none` is already there: an earlier run never restored, and the backup may be the board's real original;
   - BootNext is set: the next boot would go wherever it points (`--clear-bootnext <ip>` deletes it, if the user agrees);
   - BootOrder differs from the table in Step 0, or `BOOTAA64.efi` is present: the board does not boot what this skill assumes;
   - an "SLM-OS Session" entry or `SESSION.efi` is left over (`--session-clear <ip>` removes both, if the user agrees).

   An early stop still ends with Step 5's power-state and release items: a board forced to SD Linux for this check goes back to what was running at the start.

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

SLM-OS boots from the NVMe `SLMOS-ESP`, which only SD Linux can write. Guide: `docs/deploy/jetson-uefi-direct.md`.

**2J.1 Reach SD Linux.** If the board is already at its SD Linux (Step 1b.6), skip this. If the OS shut the board down (plug on, OS powered off), the first power-up below is `power_off`, at least 45 s, `power_on` instead of `power_cycle` (#1329). On jetson-nano-2, confirm the `power_off` and wait the 45 s first, then fetch the tokens for `power_on` and calls A and B, and use `power_on` in place of the `power_cycle` in steps 1-3 (`F11   to enter Boot Manager Menu.` then comes about 18 s after `power_on` returns).
- **jetson-nano-1:** `power_cycle(sbc_name)`, then wait for ssh in Bash (an `until ssh -o BatchMode=yes -o ConnectTimeout=5 root@<ip> true` loop, at most ~200 s). If ssh never answers, `serial_capture(sbc_name, timeout=20, tail=40)` shows what booted instead; report it and go to Step 5.
- **jetson-nano-2:** a plain `power_cycle` boots UEFI-direct SLM-OS, so go through the UEFI boot manager (`docs/deploy/jetson-uefi-direct.md`, "Ways back to SD Linux", path A). The firmware takes F11 only during a 5 s window after its prompt and drops keys sent before it, while a confirmation round trip is slower than that, so get every token first:
  1. Get confirmations for, in this order: `power_cycle(sbc_name)`; call A `serial_send(sbc_name, keys=["F11","F11","F11","F11","F11"], capture_timeout=8, capture_until="UEFI SD Device")`; call B `serial_send(sbc_name, keys=["Down","Enter"], capture_timeout=5)`. All three expire 120 s after the first one (the `power_cycle` token). The sequence below takes about 45 s plus the agent's own turnarounds.
  2. Confirm the `power_cycle` (returns after the 15 s off time).
  3. `serial_capture(sbc_name, timeout=60, until_pattern="Boot Manager", tail=1)`: the firmware prints `F11   to enter Boot Manager Menu.` about 18 s after `power_cycle` returns.
  4. Confirm call A **immediately**, with nothing else in between. Its capture shows the menu ("Please select boot device:", `SLM-OS Direct` first, `UEFI SD Device` second). The first F11 opens the menu; the remaining F11s leave the highlight on the first entry (verified 22 times on jetson-nano-2, 2026-12-02).
  5. Confirm call B. Its capture must show `L4TLauncher: Attempting Direct Boot`; that is SD Linux starting. The menu waits: it stayed open 10-15 s while a fresh call-B token was fetched.
  6. Wait for ssh in Bash, as for jetson-nano-1 (20-25 s after call B).

  **Issue steps 2, 3 and 4 as consecutive tool calls in one message** (labctl runs them in order), so call A leaves the moment the prompt capture returns: that way 21 of 21 menu entries succeeded, against 9 misses in 31 when the agent took a turn between steps 3 and 4 (10-12 s, longer than the window). Never put two `serial_capture` calls in one message: they run at the same time and split the console stream.

  If call A's capture shows SLM-OS boot lines instead of the menu, the window was missed: the board is booting SLM-OS. If call B's capture shows SLM-OS boot lines instead of `L4TLauncher`, the menu opened but `Down` was lost and `Enter` picked "SLM-OS Direct" (2 of 23 menu entries on 2026-12-02, cause not established). Either way, start again from 1 with new tokens.

**2J.2 Record the before state.** Step 1b.7 (`--check`), if not done yet.

**2J.3 Deploy** with one Bash call (the script waits for ssh itself, up to 240 s). Pick the form:
- **Single run (default):** `scripts/jetson-uefi-deploy.sh --session <ip> build/kernel/slmos.bin`. Writes `\EFI\SLMOS\SESSION.efi`, creates the boot entry "SLM-OS Session" if it is missing (outside BootOrder, so nothing boots it but BootNext), sets BootNext to it and reboots. `SLMOS.efi` and any backup are untouched, so an interrupted run (claim lapse, lost context) leaves the board booting its usual default.
- **`--runs N` on jetson-nano-2, `--keep`, `--replace-default`:** `scripts/jetson-uefi-deploy.sh <ip> build/kernel/slmos.bin` (or with `BOOT=none` for `--runs`: no BootNext, no reboot). Copies the image to `SLMOS.new`, renames `SLMOS.efi` to `SLMOS.efi.prev` and `SLMOS.new` to `SLMOS.efi`. On jetson-nano-2 this is the board's power-on image until Step 5 restores it: an interrupted run leaves every later power cycle booting the test image, so finish Step 5 before letting the claim go.

Either form is one ESP transaction: `fsck.vfat -n` first (refuses a dirty FAT), the write, unmount, flush of the drive's write cache, caches dropped, `fsck.vfat -n` again, and every file's sha256 read from a fresh read-only mount and compared with the local image. **Only when all of that passes** does the script set BootNext and start `systemctl reboot` in the background, so it returns 0 just before the board goes down. Check the output:
- **Exit 0:** `esp: EFI/SLMOS/<file> sha256=<16 hex>` equals Step 1's 16 hex digits (the script already compared the full hash before setting BootNext). Go to Step 3 at once: the reboot is under way, and the banner is ~40 s away.
- **Exit 3, `PREV_EXISTS`** (replacing forms only): an earlier run left a backup. Nothing was written. Stop and ask, as for Pi 5. If the user says the earlier run was a deliberate `--keep`, rerun with `PREV=replace` (the current image becomes the backup) or clear it first with `--clear-prev`.
- **`NO_ORIGINAL`:** the ESP had no `SLMOS.efi`; an empty `SLMOS.efi.none` marks that, and Step 5's `--restore` deletes the new image instead.
- **Exit 5, `ESP_NOT_PRESENT`:** the ESP device node was not there 30 s after ssh answered (udev still probing the NVMe, #1328). Nothing was read or written, and it is not a FAT error: don't report it on #1187. Rerun the same command once after 10 s; a second exit 5 means the disk or its partition is missing: stop and report it, then Step 5's power-state and release items.
- **Exit 1 or 2:** no BootNext was set and no reboot started (the reboot is the script's last action, after every check), so the board is still at SD Linux. Read which step failed:
  - `fsck ... BEFORE the write`, a usage error or "not a PE image": nothing was written. Report it (a dirty FAT goes on #1187), then Step 5's power-state and release items; no restore.
  - `fsck ... AFTER the write` or `checksum mismatch`: the ESP is in an unknown state. Run `--check <ip>`, report both outputs, don't repair and don't power-cycle into it; stop and ask.
  - ssh or scp errors: run `--check <ip>`; if it matches the before record, nothing changed (Step 5's power-state and release items only); otherwise stop and ask.

**2J.4** Go to Step 3.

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

1. Wait for the shell with one capture: `serial_capture(sbc_name, timeout=<90 Pi 5 | 120 Jetson>, until_pattern="slmos>|PANIC|panic|Unhandled Exception|L4TLauncher|login:", tail=40)`.
   - If it times out with no failure line, the prompt line may have been interleaved with DHCP lines (seen on Jetson UEFI boots): `serial_send(sbc_name, data="", capture_until="slmos>", capture_timeout=10)`; a `slmos>` reply means the shell is up.
   - **Jetson: confirm the image.** `serial_send(sbc_name, data="kernel status", capture_until="running kernel", capture_timeout=10)`: the `sha` must be the build's short sha (Step 1). A different sha means the firmware booted another image: FAIL.
2. **On a timeout or panic,** report the last captured lines, mark the run FAIL, and go to Step 5. On Jetson, `L4TLauncher` or `login:` means the firmware skipped SLM-OS and booted SD Linux (see the deploy guide's Troubleshooting: `reloc: ABORT`, not a PE file, BootNext not set).
3. **Scan the capture for problems:**
   - errors: `[ERROR]`, `[FAIL]`, `panic`, `fault`, `exception`, `Synchronous`, `Unhandled Exception in EL3`;
   - warnings: `[WARN]`, `warning`.

   Expected noise to ignore:
   - `[TELNETD] autostart: net_init failed` on Pi 5 without a network;
   - `cdc_ecm: network connection down` on Jetson (kexec-era note; not re-checked on UEFI boots, so report it if it shows up).

## Step 4: Run shell commands

For each requested command:
```
serial_send(sbc_name, data="<cmd>", capture_until="slmos>", capture_timeout=<s>)
```

- **Always set `capture_until`** to a literal `slmos>`, not `&gt;`. Without it the call blocks for the whole timeout.
- For commands whose output ends with a known line (for example, a bench footer), match that line instead.
- **Garbled first characters** of the echoed command are a known cosmetic labctl issue. The command itself arrives intact; `Unknown command` means the build lacks it (for example `adduser` without `NET_SSHD=ON`).
- **On Jetson, output can slip to the next send.** Right after boot, the first command's output sometimes arrives with the following send (seen after kexec; on UEFI boots, boot-time lines such as the DHCP messages interleave the same way). If a reply is empty or belongs to the previous command, send it again.
- **Bench timeouts:** give `bench sched-policy` up to 90 s and set `capture_until` to its last line, `no winning policy`.

## Step 5: Restore, release, report

These run on every path, including failures and early stops (an early stop skips only the restore of files it never changed).

**Restore** unless `--keep` was given or the user asked to leave the new kernel installed:
- **Pi 5:** one `sdwire_update(sbc_name, 1, ..., reboot=<started on>)` call. It powers the board off before switching the card, so no separate `power_off` is needed, and `reboot=false` leaves the board off.
  - For each name that existed before the deploy: rename `"<kernel>:<kernel>.test"` and `"<kernel>.prev:<kernel>"`, then delete `"<kernel>.test"`.
  - For each name the deploy created: delete `"<kernel>"`.

  This leaves the card exactly as found. Example with one existing name: `renames=["<kernel>:<kernel>.test", "<kernel>.prev:<kernel>"], deletes=["<kernel>.test"]`.
- **Jetson (UEFI-direct):**
  1. Reach SD Linux (Step 2J.1).
  2. Undo the deploy, with the same flush and on-disk checks and no reboot:
     - after `--session`: `scripts/jetson-uefi-deploy.sh --session-clear <ip>` (deletes `SESSION.efi`, the "SLM-OS Session" entry, and a BootNext still pointing at it);
     - after a replacing deploy: `scripts/jetson-uefi-deploy.sh --restore <ip>` (renames `SLMOS.efi.prev` over `SLMOS.efi`; after `NO_ORIGINAL` deletes the new image and the marker). Exit 4, `NOTHING_TO_RESTORE`, means the deploy never got as far as the backup: compare `--check` with the before record instead.
  3. Record the **after** state: `scripts/jetson-uefi-deploy.sh --check <ip> <sha256 of SLMOS.efi from the before record>` (exits non-zero on a mismatch). If a BootNext shows up that was not in the before record (a deploy that set it and never rebooted), `--clear-bootnext <ip>`. Put the before and after `\EFI\SLMOS` listings and boot variables side by side in the report; they must be identical, BootCurrent aside.
  4. Return the board to what was running at the start (Step 1b.6). SD Linux has its rootfs on the SD card, so shut it down cleanly before any power cut:
     - **off:** `ssh root@<ip> 'systemctl poweroff'`, wait for ping to stop (~20 s), then `power_off(sbc_name)`;
     - **SLM-OS on jetson-nano-2:** `ssh root@<ip> 'systemctl poweroff'`, wait for ping to stop, then `power_off(sbc_name)`, at least 45 s, `power_on(sbc_name)` (never `power_cycle` after an OS poweroff, #1329), capture to `slmos>` (Step 3.1) and run `kernel status`: the sha must be the one recorded in Step 1b.6. That proves the board is back in service, not just that the file hash matches;
     - **SD Linux:** leave it there.
- **Jetson (deprecated kexec, `--kexec`):** the deploy replaced `/root/slmos.elf` on the board's disk, so put it back:
  1. Reach SD Linux as in Step 2J.1.
  2. Restore the file:
     - **After a backup:** `ssh root@<ip> 'mv /root/slmos.elf.prev /root/slmos.elf && sync; sha256sum /root/slmos.elf'`.
     - **After `NO_ORIGINAL`:** `ssh root@<ip> 'rm -f /root/slmos.elf && sync'`.

  The board is then left at Linux with `/root/slmos.elf` as it was found. If it started off, call `power_off` after the restore.

**With `--keep`:** the new kernel stays installed. Clear the backup, or the next run's leftover-backup check stops on it. The power-state item above still applies.
- **Pi 5:** to clear it, run one `sdwire_update(sbc_name, 1, deletes=["<kernel>.prev", ...], reboot=<started on>)`, listing each `.prev` the deploy made. To keep the backups instead, list them in the report.
- **Jetson (UEFI-direct):** `--keep` uses the replacing deploy. From SD Linux, `scripts/jetson-uefi-deploy.sh --clear-prev <ip>` (deletes `SLMOS.efi.prev` and an `SLMOS.efi.none` marker); or leave the board at the SLM-OS shell, and the report must then say that `SLMOS.efi.prev` still needs clearing or restoring. The after `--check` then differs from the before record in `SLMOS.efi` only (and in the backup, if kept): list that difference. On jetson-nano-2 the new image is now every user's power-on default; say so.
- **Jetson (deprecated kexec):** to clear it, run `ssh root@<ip> 'rm -f /root/slmos.elf.prev && sync'` once Linux is up. Or leave the board at the SLM-OS shell; the report must then say that `/root/slmos.elf.prev` still needs deleting or restoring.

**Release on every path,** including failures and early stops: `release_sbc(sbc_name)`.

**Report:**
```
Deploy & Test: <sbc>  (<branch> @ <short sha>, rebased: yes/no)
-----------------------------------------------------------------
Build:   make kernel PLATFORM=<P> <flags> ... OK  (sha <16 hex>)
Deploy:  <Pi 5 sdwire | Jetson UEFI session | Jetson UEFI replace (backup) | Jetson kexec (deprecated)> ... OK
Boot:    'slmos>' after <N> s ... PASS | FAIL (<last lines>)  [kernel status sha <short sha>]
Command: <cmd>
         <relevant output lines>
Errors:  <lines> | none
Board:   <restored, off | restored, back at SLM-OS <sha> | restored, at SD Linux | left on new kernel (--keep), <backup state>>
State:   <Jetson: before/after --check listings and boot variables, identical | differences>
```
Post hardware results on the GitHub issue being worked on, if there is one.

## Boot reliability mode (`--runs N`)

CLAUDE.md asks for at least 10 runs. `boot_test` takes at most 3 runs per call in this lab (labctl serializes calls across boards; see CLAUDE.md): repeat the call until N runs are done and sum the results. If any call's result starts with `Stopped:`, report the series as incomplete (runs done so far, and why), not as a pass rate.

- **Pi 5:** first do the Step 2 deploy with the backup renames and `reboot=false`. Then:
  ```
  boot_test(sbc_name, expect_pattern="slmos>", runs=<≤3>, timeout=90)
  ```
  Leave out `image` and `dest`: the kernel is already on the card, and passing them makes `boot_test` overwrite it with no backup.
- **jetson-nano-2:** every power cycle boots `SLMOS.efi`, so `boot_test` works directly; these are cold boots.
  - **Once, before run 1:** Steps 2J.1-2J.2, then `BOOT=none scripts/jetson-uefi-deploy.sh <ip> build/kernel/slmos.bin` (backup, flush, on-disk check; no reboot).
  - **Run 1 by hand:** `ssh root@<ip> 'systemctl poweroff'`, wait for ping to stop, then `power_off`, at least 45 s, `power_on` (never `power_cycle` after an OS poweroff, #1329), Step 3 (capture, `kernel status` sha check, scan). This proves the loop boots the new image.
  - **Remaining runs:** `boot_test(sbc_name, expect_pattern="slmos>", runs=<≤3>, timeout=120)`, leaving out `image` and `dest`. `boot_test` matches only the pattern and does not scan for errors, so after the last call run `kernel status` once more and say in the report that runs 2-N were pattern-only.
  - **Once, after the last run:** Step 5.
- **jetson-nano-1:** a power cycle reaches SD Linux, so every run boots SD Linux first and a boot hook on it sets BootNext and reboots (`scripts/jetson-uefi-loop.sh`, #1311). These are warm reboots from Linux, not cold boots; say so in the report. BootOrder is not changed (ask the user before changing jetson-nano-1's BootOrder).
  - **Once, before run 1:** Steps 2J.1-2J.2, then `scripts/jetson-uefi-deploy.sh --session <ip> build/kernel/slmos.bin` (boots run 1 by hand: Step 3 with the `kernel status` sha check). Then `power_cycle`, wait for ssh, and `ENTRY_LABEL="SLM-OS Session" scripts/jetson-uefi-loop.sh <ip> arm <N-1>`.
  - **Remaining runs:** `boot_test(sbc_name, expect_pattern="slmos>", runs=<≤3>, timeout=240)`, leaving out `image` and `dest` (each run took 125-128 s on jetson-nano-1: SD Linux, the hook's 15 s cancel window, the reboot, SLM-OS). The hook counts down and stops at 0, so arm exactly the runs `boot_test` will do. After the last call, `kernel status` once more.
  - **Once, after the last run:** `scripts/jetson-uefi-loop.sh <ip> disarm` (waits for ssh; power-cycle first if the board is at SLM-OS: the hook's 15 s cancel window keeps it at SD Linux), then Step 5. `disarm` also clears a BootNext an interrupted run left; `status` shows the hook and boot variables.
- **`--kexec` (deprecated):** `boot_test` can't kexec, so loop by hand.
  - **Once, before run 1:** do the kexec Step 2's backup, `scp` and `sync`.
  - **Each run:** reach Linux as in Step 2J.1, start `slmos-kexec /root/slmos.elf` the same detached way, then capture (Step 3). Don't repeat the backup: from run 2 on, `/root/slmos.elf.prev` exists and the check would stop the run.
  - **Once, after the last run:** Step 5.

Either way, report pass/fail with the failure pattern, for example "3/10 failed, all stalled after `[GA10B-P6]`". Then do Step 5.

## Networking smoke mode (`--net-smoke`, Jetson UEFI-direct)

Checks both NICs after a UEFI-direct boot: eth0 (onboard RJ45, RTL8168) and usb0 (USB Ethernet). For each: DHCP bound, ping, ARP (the reply comes from that NIC's MAC), TCP shell (port 2323), SSH (port 2222) and iperf3 (port 5201). The board-side steps go through labctl serial; the host half is `scripts/tests/jetson-uefi-net-smoke.sh`.

1. Build with `NET_SSHD=ON` (the default build has no SSH daemon and no `adduser`; pass `--no-ssh` to the script otherwise) and boot it (Steps 1-3; the session image keeps the board's default untouched).
2. `serial_send(sbc_name, data="ifconfig", capture_until="slmos>", capture_timeout=10)` until both interfaces show `flags=UP,DHCP(bound)` (eth0 binds a few seconds after the prompt). Save the reply to a scratchpad file.
3. Make a random password for this run, then `adduser root <pw>` (the reply must say `adduser root: ok`) and `iperf3d start`.
4. `scripts/tests/jetson-uefi-net-smoke.sh --ifconfig <file> --require eth0,usb0 --password <pw>` (set `IPERF3=` if iperf3 is not on PATH). It prints one line per check and `net-smoke: PASS` or `net-smoke: FAIL (<n> checks failed)`. The SSH check logs in with the password and sends `net status` on stdin (SLM-OS's sshd starts its shell for an exec request too, so `ssh host <cmd>` does not run `<cmd>`).
5. On a failure, `net status` on the serial shell, and report it with the script's output.
6. Clean up: `iperf3d stop`. The user stays until the next boot: `deluser` refuses to remove the last user, and `/mnt/files` is RAM-backed on Jetson, so Step 5's power cycle or shutdown clears it.

Report the per-check lines and the iperf3 numbers in the Step 5 report.
