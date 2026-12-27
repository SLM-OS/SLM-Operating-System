---
name: deploy-and-test
description: Build SLM-OS, deploy it to a lab board through labctl (Pi 5 via SDWire, Jetson UEFI-direct via the NVMe ESP from SD Linux), boot to the shell, run shell commands, and report. Use when the user says "deploy", "test on hardware", "flash and boot", "check on pi-5-N / jetson-nano-N", "boot test N times", or invokes /deploy-and-test.
argument-hint: "<sbc-name> [build flags, e.g. AI_SCHED=ON] [--runs N] [--cmd \"<shell cmd>\" ...] [--keep] [--replace-default] [--net-smoke]"
---

<!--
SLM-OS's own deploy skill, tracked in this repo. It is NOT labctl's generic
deploy-and-test skill and must not be replaced by labctl's installer
(`labctl skill install`, Embedded-Lab-Control#106): on 2026-12-08 the
installer overwrote this file with its generic version, which has none of the
Jetson UEFI-direct path or the lab rules below. If an install shows this file
as modified, restore it with `git checkout -- .claude/skills/deploy-and-test/SKILL.md`.
labctl's generic skill is reference material only; new labctl features are
added here by hand.
-->

# Deploy and Test (SLM-OS)

Build, deploy, boot, run shell commands and report, on one lab board. First
adapted from labctl's generic skill (now at `~/projects/Embedded-Lab-Control/.claude/skills/deploy-and-test/SKILL.md`, reference only),
with the SLM-OS rules from CLAUDE.md and memory added.

**Hard rules (CLAUDE.md "labctl Is the Only Hardware Interface"):**
- Use the labctl MCP tools only, never the labctl CLI.
- Never `mount`, never touch `/dev/sd*`, no `nc` / `picocom`, never stop or restart ser2net.
- The one non-labctl step is the Jetson deploy: ssh/scp to the board's SD Linux. ESP writes and boot-variable changes (BootNext, boot entries) go only through `scripts/jetson-uefi-deploy.sh` (and, for jetson-nano-1's warm-reboot boot hook, `scripts/jetson-uefi-loop.sh`), never by hand: the deploy script flushes the drive cache and checks every write on disk (#1187). A cold boot of a session image goes through the script too: `--session --no-reboot` sets BootNext and powers SD Linux off (#1539, Step 2J.3). Other ssh use is read-only (waiting for ssh, `findmnt`) or a clean `systemctl poweroff`.
- **No BL31 / TF-A flashing** on any board (#976).
- **Don't read `files.lfs` through labctl** (`0:/slmstore/files.lfs` on a Pi 5 card, 32 MB, or 8 MB if an older build created it: an `sdwire_cat` of it dropped the session's labctl connection on 2026-11-15). `sdwire_hash` it if a check needs it.
- If labctl misbehaves, record the defect. If it blocks the run, stop and tell the user rather than working around it.
- **After the lab host's labctl is updated,** reconnect the labctl MCP server (`/mcp`, then reconnect labctl) or start a new session before the run: a long-lived session keeps its old server process, and with it the old labctl (Embedded-Lab-Control#137). Never kill labctl processes on the lab host; that is the operator's job.
- **Jetson: after any OS-initiated poweroff, never `power_cycle`** (#1329). Once the OS has shut down (SD Linux `systemctl poweroff`, or an SLM-OS poweroff), wait for ping to stop, then call `power_off(sbc_name)`, wait **at least 45 s**, then `power_on(sbc_name)`. jetson-nano-2 came up silent (no firmware output, no ping) after `systemctl poweroff` and a 15 s `power_cycle` twice on 2026-12-02 and once in the kexec-sunset Phase 2 run (2026-12-03), once after a 3 s `power_off`/`power_on`, and once more on 2026-12-08 after a 12 s `power_off`/`power_on`. Every silent board came back with 45 s or more off. A 10-per-arm trial on 2026-12-03 had 15 s cycles boot 10/10, so the cause is not established and 45 s is a margin, not a measured threshold. `power_cycle` from a running SLM-OS (no OS poweroff before it) is unaffected: 0 silent boots in about 35 such cycles, `boot_test` included.
- **SLM-OS running: `shutdown` before a power-off** (#1561). Before `power_off` (or an `sdwire_update`, which powers the board off itself) on a board that is at `slmos>` with an image that has the command, run `serial_send(port_name=<sbc>, data="shutdown", capture_until="Powering off", capture_timeout=15)` and wait 5 s. It saves `/mnt/files` and powers off.
  - On a Jetson this is an OS poweroff: the rule above applies (`power_off`, at least 45 s, `power_on`, never `power_cycle`). The command prints the same rule.
  - `SYNC FAILED` and `refused` in the reply mean that something is not saved and the board is still up: report it before cutting the power.
  - Go straight to the power-off, without `shutdown`, for an older image (`Unknown command`), a hung board, or a deliberate power-cut test. `power_cycle` and `boot_test` from a running SLM-OS stay as they are, and SD Linux keeps its `systemctl poweroff`.

**Destructive tools** (in this skill `sdwire_update`, `power_cycle`, `power_off`, `serial_send`, `boot_test`; also `sdwire_to_host`, `flash_image`, `enter_recovery`, `exit_recovery` and the actuator tools. `power_on` is not one: it needs no token):
- The first call returns `status: confirmation_required` with a `confirm_token`.
- Check the plan, then repeat the call with identical arguments plus the token. The token is single-use and lasts 120 s.
- In the steps below, "call X" means both calls.

**Board policy** (`docs/lab-operations.md`, "Board policy"): modify the board as the task needs, leave it functional (a plain power-on boots a working OS or SLM-OS, and its deploy path still works), declare every change, and state the board's power-on behaviour at the end. The board's files and settings do not have to go back exactly as found, but the run has to say exactly what it left. The power state ends as the task specifies, or as found when the task doesn't say (Step 5).

**labctl features this skill uses** (checked against the live server's tool list on 2026-12-14).

| Feature | Tool or field | Status |
|---|---|---|
| Custody on claim | `claim_sbc(..., custody_id)` returns `custody`: `activity_since_your_release`, `holders_since`, `actions_since`, `last_fingerprint`, `warning`; `get_custody(sbc_name, custody_id?, since?)` has the full record | live (Embedded-Lab-Control#85) |
| Release statement | `release_sbc(sbc_name, summary, functional_state, functional, fingerprint)` | live (#85) |
| Change declarations | `record_change(sbc_name, category, description, revert_hint)`; needs the active claim; at most 100 per claim | live (#86) |
| Power now | `power_read(sbc_name)`: `watts`, `volts`, `amps`, `outlet_on`, `measured_at`, `server_time`, `outlet_shared_with` | live (#94) |
| Faster power sampling | `power_watch(sbc_name, minutes)`: the outlet is read about 3 times a second instead of about every 5 s, until the returned `until` time (`minutes=0` stops it) | live (#94) |
| Power over a window | `power_samples(sbc_name, since, until, include_samples, max_samples)`: `energy_joules`, `mean_watts`, `min_watts`, `max_watts`, `sample_count`, `coverage`, `gaps`, `readings_pending` | live (#94) |
| Card file hash | `sdwire_hash(sbc_name, partition, path, algorithm="sha256")`; board off, or the card already on the host | live |
| Board address and console | resource `lab://sbcs/<sbc>` (`primary_ip`, `ssh_user`, `serial_ports`, `power_plug`) | resource only; no tool yet (#103) |
| Expect-and-send | server-side wait-for-pattern-then-send | not on the server yet (#83): jetson-nano-2's F11 menu keeps the Step 2J.1 method |

**Arguments.** Most tools take `sbc_name`. The serial tools take **`port_name`** instead: `serial_capture(port_name, timeout, until_pattern, tail)` and `serial_send(port_name, data, keys, capture_until, capture_timeout, ...)`. Pass the board name (`port_name="jetson-nano-1"`): labctl resolves an SBC name to its console port. The port aliases themselves (`port-2-3` and so on) are in the labctl MCP resources `lab://ports` and `lab://sbcs`; an agent without resource access uses the board name. Below, `sbc_name` and `<sbc>` both stand for the board name.

**Announce waits.** Before any call that leaves the user waiting more than 5 s (builds, boot captures, long `serial_send`), say what is running and roughly how long.

## Step 0: Resolve the run

From `$ARGUMENTS` and the request, work out the following. Ask only if the target board is unknown.

| Item | Pi 5 (`pi-5-1`, `pi-5-2`) | Jetson (`jetson-nano-1`, `jetson-nano-2`) |
|---|---|---|
| Build | `make kernel PLATFORM=RASPI5 <flags>` | `make kernel PLATFORM=JETSON_ORIN_NANO <flags>` |
| Artifact (two-board run: `build/kernel-<sbc>/slmos.bin`, Step 1) | `build/kernel/slmos.bin` | `build/kernel/slmos.bin` (PE image) |
| Deploy | `sdwire_update`, partition 1 | from SD Linux, `scripts/jetson-uefi-deploy.sh`: by default a one-shot **session image** (`\EFI\SLMOS\SESSION.efi`, booted once with BootNext; the board's default image untouched). `--runs` on jetson-nano-2, `--keep` and `--replace-default` replace `\EFI\SLMOS\SLMOS.efi` and keep the old one as `SLMOS.efi.prev` |
| Shell prompt | `slmos>` | `slmos>` |
| Boot to prompt | ~15 s | measured on jetson-nano-2 (2026-12-02): banner ~40 s after the script's reboot, `slmos>` a few s later; plain `power_cycle` to `slmos>` ~35-40 s. Reaching SD Linux first: ~65 s on jetson-nano-1 (cold boot falls through to it), ~45-55 s on jetson-nano-2 (F11 boot manager, Step 2J.1; ~1.5 min more per missed F11 window) |

- Flags are whatever the change needs: `AI_SCHED=ON`, `EVICTION_MODELS=ON`, `JETSON_HW_TICK=OFF`, `NET_SSHD=ON` (the default build has no SSH daemon and no `adduser`), and so on.
- Always run `make kernel-clean` first when switching platform or flags (with the build's `KERNEL_BUILD_DIR`, if one is set).
- `--keep` leaves the new kernel installed. The default is to take the test image off again at the end (Step 5), so the board's own image stays its power-on default. On jetson-nano-2, `--keep` makes the new image the board's power-on default for every later user: declare it, and say so in the release `functional_state`.
- `--replace-default` (Jetson): deploy over `SLMOS.efi` (with backup) for a single run too, for example to test the "SLM-OS Direct" entry itself. Not needed otherwise; the session image boots the same file contents.
- `--net-smoke` (Jetson UEFI-direct): run the networking smoke test after boot (section at the end).
- **Older Jetson numbers are not comparable.** GPU, network and camera results come from SLM-OS's own cold bring-up at UEFI clocks. Numbers from before the kexec sunset (#1252, ADR 0018) were measured on Linux state inherited through kexec; when comparing with one, say so.
- **Rebase check.** If the result will be reported as "hardware-verified" for shared infrastructure, `git log HEAD..origin/main` must be empty first (after a `git fetch`). A self-contained check on an un-rebased branch is fine; say which it was. After a later rebase or a merge of `origin/main` into the branch, verify on hardware again only if the incoming changes touch code the hardware test exercised: anything built into the board image (kernel, platform code, the runtime linked into the image) plus the boot files and scripts used on the board, not docs, host tools, CI, or tests that are not in the image. Further commits of the change itself fall under CLAUDE.md's Post-Change Checklist, step 4: again if they affect the board, not for docs, comments, host tools, CI or tests that are not in the image.
- Board IPs and other lab config live in labctl; don't hard-code them here or in memory. For a Jetson, read the address from the labctl MCP resource `lab://sbcs/<sbc>` (`primary_ip`; SD Linux answers on it, as `ssh_user` root; the console is `serial_ports[].alias`). No labctl tool returns it yet (Embedded-Lab-Control#103): read it with Claude Code's `ReadMcpResourceTool` (loaded through ToolSearch; `server="labctl"`); only an agent with no resource access asks whoever started it. Use only that address: the hostname (`slmos-1.local`) resolves to the USB-C link `192.168.55.1`.

What each Jetson boots, as set up (check it in Step 1b; don't trust this table over the board). Both boards have "SLM-OS NVMe" (outside BootOrder, the deploy's BootNext target) for `\EFI\SLMOS\SLMOS.efi` on the NVMe ESP; only jetson-nano-2 also has "SLM-OS Direct", in BootOrder, for the same file. Entry numbers are per board: `0009` is "SLM-OS Direct" on jetson-nano-2 but an HTTPv4 network entry on jetson-nano-1, and the firmware's own NVMe entry is `0008` on jetson-nano-2 and `0002` on jetson-nano-1.

| Board | Plain `power_cycle` boots | BootOrder (as set up) | SLM-OS entries `--check` prints | SD Linux is reached by |
|---|---|---|---|---|
| jetson-nano-1 | SD Linux: `0002` (NVMe, no `BOOTAA64.efi`) falls through to `0001` "UEFI SD Device" | `0002,0001,0008,0007,000A,0009,0000,000B,000C` (read 2026-12-18; the 2026-12-08 order also had `0006,0005,0004,0003` after `0007`) | `Boot000D* SLM-OS NVMe` only; no "SLM-OS Direct" | `power_cycle`, then ssh |
| jetson-nano-2 | UEFI-direct SLM-OS through `0009` "SLM-OS Direct" (since 2026-11-30, #25) | `0009,0001,0008,0007,0003,0005,0002,0004,0000,0006` (read 2026-12-27 and accepted by the owner that day; the order recorded 2026-11-30 also had `000D,000C,000B,000A` after `0007`) | `Boot0009* SLM-OS Direct`, `Boot000E* SLM-OS NVMe` (recreated with these numbers 2026-12-07) | F11 boot manager over serial (Step 2J.1) |

## Step 1: Build

1. Run the build in the background; Jetson builds can exceed the 10-minute Bash limit. Run make through a login shell, `bash -lc 'make kernel PLATFORM=<P> <flags>'`, or the build stops at `cargo: not found`.
2. On failure, show the last 30 lines and stop. No board is claimed yet.
3. Record the artifact's full sha256 (Step 2.5 compares all of it on a Pi 5; the report and the Jetson deploy script show the first 16 hex digits) and the build's short git sha: after boot, `kernel status` prints `running kernel: SLM-OS <v> (build <stamp>, sha <short sha>)`, which tells which image the firmware loaded. Step 3 checks that sha on a Jetson; on a Pi 5 the image check is Step 2.5's `sdwire_hash`.

**Two-board runs: one build output directory per board,** never a shared `build/kernel/slmos.bin`. Add `KERNEL_BUILD_DIR=build/kernel-<sbc>` to the make command line (not the environment), for example `bash -lc 'make kernel PLATFORM=RASPI5 KERNEL_BUILD_DIR=build/kernel-pi-5-2'`, and use `build/kernel-<sbc>/slmos.bin` wherever the steps below say `build/kernel/slmos.bin` (for a Pi 5, the staged copy of it, next paragraph). The Makefile's lock runs two `make kernel` calls one after the other.

Order of work for two boards:
1. Commit the change, then `bash -lc 'make test'` on its own (it uses another lock, so never beside a `make kernel`).
2. Both builds, one after the other.
3. Simplest: one board from claim to release (Steps 1b-5, a boot series included), then the other. Either board can go first. Overlapping them is allowed, but one labctl server runs one call at a time: keep every call short, and start a Jetson boot capture only with no other long call in flight (CLAUDE.md).

**Pi 5 image path.** labctl reads images only from its `mcp.allowed_read_paths` (`list_images` shows them): the main checkout's `build/kernel` and `/var/lib/labctl/images`. An image built into the main checkout's `build/kernel` needs no copy: pass its absolute path. Any other image (a git worktree's build, a `build/kernel-<sbc>` directory) is copied into the main checkout's `build/kernel/` under a unique name (`slmos-<task>-<sbc>.bin`): pass that absolute path as the copy source in Step 2.4, and delete it after the deploy. Jetson deploys need no copy: the script takes any path.

## Step 1b: Verify live state, then claim

Before trusting any docs (CLAUDE.md "Hardware Debugging Methodology", step 0; checklist in `docs/lab-operations.md`, "Verify live board state first"):

1. **Health:** `run_health_check(sbc_name)` reports power, ping and serial. Note the **starting power state**: Step 5 returns the board to it unless the task specifies another.
2. **Claims:** `list_claims`. If another agent holds the board, report who and stop. `request_sbc_release(sbc_name, reason)` may be used; don't force anything.
3. **Bindings:** `bindings_list(sbc_name)`, then `actuation_status(sbc_name, purpose)` for each binding (a Jetson's is `purpose="recovery_mode"`). A Jetson `recovery_mode` binding left `asserted` holds the board in USB Force Recovery: silent console, no network. Fix that after the claim (item 4), or report it, before going further.
4. **Claim:** `claim_sbc(sbc_name, ..., reason="deploy-and-test: <what>", agent_name="claude-code-<task>", custody_id="<task id>", context={branch, issue})`. Pi 5: `duration_minutes=30` for a single run, N × 2 + 10 for `--runs N` (each labctl call on the board restarts the clock). Jetson: `hold="session"` (a single run reaches SD Linux twice, and each missed F11 window adds ~1.5 min), released in Step 5. `custody_id` names the task, not the session (the branch name, or the issue, such as `slmos/1365-sched-1`): a resumed session of the same task then keeps one identity, and a different task's claims show as activity. Leave it out only for a one-off run.
5. **Read the custody block** in the claim result (`custody`; `get_custody(sbc_name)` has the full lists):
   - **`activity_since_your_release: false`:** nothing on record since this task's last claim ended. Proceed; the deploy steps' own checks still run.
   - **`activity_since_your_release: true`** (another holder, actions outside any claim, a labctl config change, or `history_complete: false`, which every first claim of a task reports): **verify the board before relying on anything remembered or documented.** The verification is the live record this skill already takes: on a Jetson, Step 1b.9's `--check` (and `kernel status` if SLM-OS is running); on a Pi 5, Step 2.1-2.3 plus `sdwire_hash(sbc_name, 1, "<kernel>")` while the board is off. Compare it with `last_fingerprint` and with each `holders_since` statement (`summary`, `functional_state`, `functional`), and say in the report what changed (or "custody showed activity; the board matched the last fingerprint").
   - **`warning`** (the last holder said `functional: no`, or ended without a statement): read it, then verify as above. A board left broken is reported to the user before deploying onto it.
   - Custody records only what went through labctl. Changes over SSH to a board's OS, direct console sessions and bench work are not in it, so "no activity" is "none on record". On a Jetson every deploy still runs Step 1b.9.
6. **Renew** a fixed claim with `renew_sbc_claim` before any long gap.
7. **Start the change log.** Keep a list for the run: every modification the run makes to the board (ESP files, boot entries, BootOrder, BootNext, Pi 5 card files such as `kernel_2712.img` swaps and `.prev` backups, packages on SD Linux, partitioning), each with how to revert it. Also call `record_change` at each change, with a category from labctl's set (`storage` for image and file writes, `boot` for entries, order, BootNext and `config.txt`, `software` for packages and services on SD Linux or Pi OS, `firmware`, `config`, `hardware`, `other`), a one-line description and a `revert_hint` (for example `scripts/jetson-uefi-deploy.sh --session-clear <ip>`). A revert is recorded the same way ("reverted: ..."): the declarations can't be edited, so without it the next holder sees the change as still in place. One call can cover the changes one command made. Step 5 puts the list in the release `summary`.
8. **Jetson: what is running now.** If the board is on: SD Linux if ssh answers on the primary IP and `findmnt -n -o SOURCE /` is `/dev/mmcblk0p1`; otherwise `serial_send(port_name=<sbc>, data="kernel status", capture_until="running kernel", capture_timeout=10)` shows a running SLM-OS and which build (if the capture stops before the sha, follow with a short `serial_capture`: Step 4's Embedded-Lab-Control#137 note). Record it (off / SD Linux / SLM-OS `<sha>` / unknown): Step 5 returns the board to it unless the task specifies an end state.
   **Neither answers, but the outlet is on:** `power_read(sbc_name)` tells an OS that powered itself off from a hung one.
   - **About 0 W** with `outlet_on` true: the OS is powered off. (On record is one reading: jetson-nano-2, 0.0 W after SLM-OS `shutdown`, 2026-12-16. None is recorded after a Linux poweroff.) Record it as off. The next power-up is `power_off`, at least 45 s, `power_on` (#1329).
   - **Several watts** (an idle Jetson reads about 8 to 14 W): it is running, booting or hung. `serial_capture(port_name=<sbc>, timeout=20, tail=40)` and an empty `serial_send` show which. No output at all: hung, or held in USB Force Recovery (item 3). Record it as unknown. SD Linux may be what hung, so ask the user before cutting the power, unless this run itself saw SLM-OS start last: then `power_off`, at least 45 s, `power_on`.

   **Pi 5: what is running now.** If the board is on, send an empty `serial_send(port_name=<sbc>, data="", capture_until="slmos>", capture_timeout=10)`. `slmos>`: SLM-OS, so `shutdown` comes before the power-off (hard rules). `login:` or a Linux prompt: Pi OS is running; ask the user before cutting its power. Silence: halted or hung; `power_off` is fine. Either way count it as off, leave it off at the end, and say so in the release. (A halted Pi 5 is not at 0 W: pi-5-2 about 1.2 W, 2026-12-16.)
9. **Jetson boot state** (once SD Linux is up, Step 2J.1): run `scripts/jetson-uefi-deploy.sh --check <ip>` and keep its output as the **before** record. It checks the ESP (`fsck.vfat -n`, caches dropped, fresh read-only mount) and prints every file in `\EFI\SLMOS` with size and sha256 (`SLMOS.efi`, a leftover `SLMOS.efi.prev` or `SLMOS.efi.none`, a `SESSION.efi`), warns if `\EFI\BOOT\BOOTAA64.efi` is present, and prints BootCurrent, BootNext, BootOrder and the `SLM-OS` entries. The power-on default is what BootOrder says, read with the board's entry names from the Step 0 table (jetson-nano-2: `0009` "SLM-OS Direct" first, so SLM-OS; jetson-nano-1: `0002`, the NVMe with no `BOOTAA64.efi`, falls through to `0001`, so SD Linux). `--check` prints an `efi: BootNext` line only when BootNext is set, and session lines only when a session file or entry exists. Stop and ask if:
   - fsck reports errors (don't repair it; report it on #1187). Exit 5, `ESP_NOT_PRESENT` ("ESP device not present"), is not that: right after SD Linux boots, udev may not have created `/dev/disk/by-partlabel/SLMOS-ESP` yet, and the script already waited 30 s for it (#1328). Run the same command once more after 10 s; if it exits 5 again, stop and report it (the NVMe or its partition table is missing), not on #1187;
   - `SLMOS.efi.prev` or `SLMOS.efi.none` is already there: an earlier run never restored, and the backup may be the board's real original. **Accepted state (accepted by the owner, 2026-12-27):** jetson-nano-2 carries an `SLMOS.efi.prev` between runs (9260032 bytes, sha256 `b56eb010c6ec4785`, read 2026-12-27). That file with that sha is not a stop: leave it as found (no `--restore`, no `--clear-prev`) and record it in the release fingerprint. While it is there a replacing deploy exits 3 (`PREV_EXISTS`), so use a session deploy on this board (`--session`, with `--no-reboot` for a cold boot), and ask the user before a run that needs a replacing deploy. An `SLMOS.efi.prev` with another sha, an `SLMOS.efi.none`, or either file on jetson-nano-1 still stops;
   - BootNext is set: the next boot would go wherever it points (`--clear-bootnext <ip>` deletes it, if the user agrees);
   - BootOrder is not exactly the board's row in the Step 0 table, the `SLM-OS` entries printed are not that row's (an "SLM-OS Session" entry is the next item), or `BOOTAA64.efi` is present: the board does not boot what this skill assumes. Compare the strings for the board being tested; the two boards' orders and entry numbers differ;
   - an "SLM-OS Session" entry or `SESSION.efi` is left over (`--session-clear <ip>` removes both, if the user agrees).

   An early stop still ends with Step 5's power-state and release items: a board forced to SD Linux for this check goes back to what was running at the start (jetson-nano-1 found running SLM-OS: Step 5's own item), unless the task specifies an end state.

## Step 2: Deploy

### Pi 5 (SDWire)

Read or write the card only with the board powered off. If it is on, `power_off(sbc_name)` (after Step 1b.8's check) before the first `sdwire_info`, `sdwire_ls`, `sdwire_cat` or `sdwire_hash` (Step 1b.5's included); `sdwire_update` powers it off itself. Here it stays off until item 6.

1. **Check the card:** run `sdwire_info(sbc_name)`. SLM-OS boots from a FAT partition `p1` labelled `SLMOS`: pi-5-1's card is single-boot (that partition only), pi-5-2's is dual-boot (`p1` SLMOS plus Pi OS on `p2`/`p3`). If the layout is not what the run expects, stop and ask.
2. **Find the kernel name(s):** `sdwire_cat(sbc_name, 1, "config.txt")`.
   - If it sets `kernel=<name>`, deploy to that name only.
   - If there is no `kernel=` line, deploy to both `kernel_2712.img` and `kernel8.img`. The firmware loads `kernel_2712.img`, and a stale copy under either name can keep booting silently.
3. **Check for a leftover backup and dual boot:** `sdwire_ls(sbc_name, 1)`.
   - If any `<kernel>.prev` already exists, an earlier run never restored. That file may be the board's real original kernel, and this deploy would overwrite it. Stop and ask whether to restore it first (Step 5) or treat the current kernel as the one to keep.
   - **Accepted state on pi-5-2 (accepted by the owner, 2026-12-27):** its card carries `kernel_2712.img.prev` (4686752 bytes, April 2026) and `kernel_2712.img.pre-stab` (7398048 bytes, November 2026), read 2026-12-27. These two files with these sizes are not a stop. Leave them as found: don't delete, rename or overwrite them, and record them in the release fingerprint. Since `.prev` is taken, back the current kernel up under a task name instead (`kernel_2712.img.pre<task>`, with `kernel_2712.img.new<task>` for the copy) in item 4, and restore from that name in Step 5. Any other backup of the kernel, or either file with another size, still stops.
   - If `autoboot.txt` is there (not `autoboot.txt.disabled`), the card dual-boots and power-on boots Pi OS from partition 2: the new kernel would run only on a tryboot reboot, so Step 3's capture would see Pi OS or nothing (`docs/pi5-dual-boot-setup.md`). Stop and ask; don't rename it without the user's agreement. pi-5-2's card is dual-boot with `autoboot.txt.disabled` (SLM-OS boots) as set up.
   - Note which of the kernel names from Step 2 exist on the card; Step 5 needs that list.
4. **Deploy and back up in one call.** Copies run first, then renames. For each kernel name:
   - **If it exists on the card:** copy `"<abs path>/build/kernel/slmos.bin:<kernel>.new"`, then rename `"<kernel>:<kernel>.prev"` and `"<kernel>.new:<kernel>"`.
   - **If it doesn't exist:** copy straight to `"<abs path>/build/kernel/slmos.bin:<kernel>"`, with no renames. Step 5 deletes it.

   For example, with a single existing name:
   ```
   sdwire_update(sbc_name, partition=1,
     copies=["<abs path>/build/kernel/slmos.bin:<kernel>.new"],
     renames=["<kernel>:<kernel>.prev", "<kernel>.new:<kernel>"],
     reboot=false)
   ```
   Add each copy and rename to the change log (Step 1b.7), with its revert (the Step 5 renames).
5. **Check the card's kernel image** while the board is still off: `sdwire_hash(sbc_name, 1, "<kernel>")` for each name deployed. Its `digest` must equal the artifact's full sha256 (Step 1); `"changed": true` means hash it again. A mismatch is a FAIL before boot: report it and go to Step 5.
6. **Power on:** `power_on(sbc_name)` (no token). If the board was meant to stay off, or `power_on` refuses because the claim was lost, report it and stop.

### Jetson (UEFI-direct)

SLM-OS boots from the NVMe `SLMOS-ESP`, which only SD Linux can write. Guide: `docs/deploy/jetson-uefi-direct.md`.

**2J.1 Reach SD Linux.** (labctl has no server-side expect-and-send yet, Embedded-Lab-Control#83; when it does, use it for the F11 window below instead of the token choreography.) If the board is already at its SD Linux (Step 1b.8), skip this. If the OS shut the board down (plug on, OS powered off: about 0 W, Step 1b.8), the first power-up below is `power_off`, at least 45 s, `power_on` instead of `power_cycle` (#1329). On jetson-nano-2, confirm the `power_off` and wait the 45 s first, then fetch the tokens for calls A and B only (`power_on` needs no token), and use `power_on` in place of the `power_cycle` in steps 1-3: issue `power_on`, the prompt capture and call A as consecutive calls in one message (`F11   to enter Boot Manager Menu.` comes about 18 s after `power_on` returns).
- **jetson-nano-1:** `power_cycle(sbc_name)` (found with the outlet off: `power_on`, at least 45 s after the health check), then wait for ssh in Bash (an `until ssh -o BatchMode=yes -o ConnectTimeout=5 root@<ip> true` loop, at most ~200 s). If ssh never answers, `serial_capture(port_name=<sbc>, timeout=20, tail=40)` shows what booted instead; report it and go to Step 5.
- **jetson-nano-2:** a plain `power_cycle` boots UEFI-direct SLM-OS, so go through the UEFI boot manager (`docs/deploy/jetson-uefi-direct.md`, "Ways back to SD Linux", path A). The firmware takes F11 only during a 5 s window after its prompt and drops keys sent before it, while a confirmation round trip is slower than that, so get every token first:
  1. Get confirmations for, in this order: `power_cycle(sbc_name)`; call A `serial_send(port_name=<sbc>, keys=["F11","F11","F11","F11","F11"], capture_timeout=8, capture_until="UEFI SD Device")`; call B `serial_send(port_name=<sbc>, keys=["Down","Enter"], capture_timeout=5)`. All three expire 120 s after the first one (the `power_cycle` token). The sequence below takes about 45 s plus the agent's own turnarounds.
  2. Confirm the `power_cycle` (returns after the 15 s off time).
  3. `serial_capture(port_name=<sbc>, timeout=60, until_pattern="Boot Manager", tail=1)`: the firmware prints `F11   to enter Boot Manager Menu.` about 18 s after `power_cycle` returns.
  4. Confirm call A **immediately**, with nothing else in between. Its capture shows the menu ("Please select boot device:", `SLM-OS Direct` first, `UEFI SD Device` second). The first F11 opens the menu; the remaining F11s leave the highlight on the first entry (verified 22 times on jetson-nano-2, 2026-12-02).
  5. Confirm call B. Its capture must show `L4TLauncher: Attempting Direct Boot`; that is SD Linux starting. The menu waits: it stayed open 10-15 s while a fresh call-B token was fetched.
  6. Wait for ssh in Bash, as for jetson-nano-1 (20-25 s after call B).

  **Issue steps 2, 3 and 4 as consecutive tool calls in one message** (labctl runs them in order), so call A leaves the moment the prompt capture returns: that way 21 of 21 menu entries succeeded, against 9 misses in 31 when the agent took a turn between steps 3 and 4 (10-12 s, longer than the window). Never put two `serial_capture` calls in one message: they run at the same time and split the console stream.

  If call A's capture shows SLM-OS boot lines instead of the menu, the window was missed: the board is booting SLM-OS. If call B's capture shows SLM-OS boot lines instead of `L4TLauncher`, the menu opened but `Down` was lost and `Enter` picked "SLM-OS Direct" (2 of 23 menu entries on 2026-12-02, cause not established). Either way, start again from 1 with new tokens.

**2J.2 Record the before state.** Step 1b.9 (`--check`), if not done yet.

**2J.3 Deploy** with one Bash call (the script waits for ssh itself, up to 240 s). Pick the form:
- **Single run (default):** `scripts/jetson-uefi-deploy.sh --session <ip> build/kernel/slmos.bin`. Writes `\EFI\SLMOS\SESSION.efi`, creates the boot entry "SLM-OS Session" if it is missing (outside BootOrder, so nothing boots it but BootNext), sets BootNext to it and reboots. `SLMOS.efi` and any backup are untouched, so an interrupted run (claim lapse, lost context) leaves the board booting its usual default.
- **Cold single run (session image from a power-on, #1539):** `scripts/jetson-uefi-deploy.sh --session --no-reboot <ip> build/kernel/slmos.bin` (the two options go in either order, both before `<ip>`: an option after the IP, or a surplus argument, is a usage error, exit 2, before the board is contacted). The same write, checks and BootNext as the single run, then `systemctl poweroff` instead of the reboot, so SLM-OS starts from a cold power-on, not a warm reset out of SD Linux (#1541 shows the two differ). After exit 0 this is an OS poweroff (hard rules, #1329): wait for ping to stop, `power_off`, at least 45 s (note labctl's `server_time`, from `power_read` before and after, to report the time off), `power_on`, then Step 3 with `timeout=180`. The firmware consumes BootNext on that boot; the next power-on follows BootOrder again. Use it when a measurement needs a power-on boot (boot energy, boot time, GPU figures, #1541) and for counted cold boots on jetson-nano-1 ("Boot reliability mode"). `--no-reboot` goes with `--session` only: any other mode, or `BOOT=none`, is a usage error (exit 2) that touches nothing.
- **`--runs N` on jetson-nano-2, `--keep`, `--replace-default`:** `scripts/jetson-uefi-deploy.sh <ip> build/kernel/slmos.bin` (or with `BOOT=none` for `--runs`: no BootNext, no reboot). Copies the image to `SLMOS.new`, renames `SLMOS.efi` to `SLMOS.efi.prev` and `SLMOS.new` to `SLMOS.efi`. On jetson-nano-2 this is the board's power-on image until Step 5 restores it: an interrupted run leaves every later power cycle booting the test image, so finish Step 5 before letting the claim go.

Change log (Step 1b.7): a session deploy (with or without `--no-reboot`) writes `\EFI\SLMOS\SESSION.efi`, creates the "SLM-OS Session" entry if missing, and sets BootNext (category `storage` for the file, `boot` for the entry and BootNext; revert `--session-clear <ip>`); a replacing deploy writes `SLMOS.efi` and the `SLMOS.efi.prev` backup (revert `--restore <ip>`).

Either form is one ESP transaction: `fsck.vfat -n` first (refuses a dirty FAT), the write, unmount, flush of the drive's write cache, caches dropped, `fsck.vfat -n` again, and every file's sha256 read from a fresh read-only mount and compared with the local image. **Only when all of that passes** does the script set BootNext and start `systemctl reboot` (with `--no-reboot`, `systemctl poweroff`) in the background, so it returns 0 just before the board goes down. Check the output:
- **Exit 0:** `esp: EFI/SLMOS/<file> sha256=<16 hex>` equals the first 16 hex digits of the sha256 recorded in Step 1 (the script already compared the full hash before setting BootNext). Go to Step 3 at once: the reboot is under way, and the banner is ~40 s away. With `--no-reboot` the output ends `powering off (no reboot)`: do the ping wait, `power_off`, at least 45 s and `power_on` first, then Step 3.
- **Exit 3, `PREV_EXISTS`** (replacing forms only): an earlier run left a backup. Nothing was written. Stop and ask, as for Pi 5. If the user says the earlier run was a deliberate `--keep`, rerun with `PREV=replace` (the current image becomes the backup) or clear it first with `--clear-prev`.
- **`NO_ORIGINAL`:** the ESP had no `SLMOS.efi`; an empty `SLMOS.efi.none` marks that, and Step 5's `--restore` deletes the new image instead.
- **Exit 6, `NOT_PE`:** `jetson-uefi-deploy: NOT_PE: <file> is not a PE image (<reason>); nothing was copied`. The build artifact is wrong (for example the ELF, or a Pi 5 build): nothing touched the board. Fix the build or the path; then Step 5's power-state and release items.
- **Exit 5, `ESP_NOT_PRESENT`:** the ESP device node was not there 30 s after ssh answered (udev still probing the NVMe, #1328). Nothing was read or written, and it is not a FAT error: don't report it on #1187. Rerun the same command once after 10 s; a second exit 5 means the disk or its partition is missing: stop and report it, then Step 5's power-state and release items.
- **Exit 1 or 2:** no BootNext was set and no reboot or poweroff started (it is the script's last action, after every check), so the board is still at SD Linux. Read which step failed:
  - `fsck ... BEFORE the write` or a usage error: nothing was written. Report it (a dirty FAT goes on #1187), then Step 5's power-state and release items; no restore.
  - `fsck ... AFTER the write` or `checksum mismatch`: the ESP is in an unknown state. Run `--check <ip>`, report both outputs, don't repair and don't power-cycle into it; stop and ask.
  - ssh or scp errors: run `--check <ip>`; if it matches the before record, nothing changed (Step 5's power-state and release items only); otherwise stop and ask.

**2J.4** Go to Step 3.

## Step 3: Boot and capture

1. Wait for the shell with one capture: `serial_capture(port_name=<sbc>, timeout=<90 Pi 5 | 120 Jetson>, until_pattern="slmos>|PANIC|panic|Unhandled Exception|L4TLauncher|login:")`. Leave out `tail`: item 3 scans the whole boot.
   - If it times out with no failure line, the prompt line may have been interleaved with DHCP lines (seen on Jetson UEFI boots): `serial_send(port_name=<sbc>, data="", capture_until="slmos>", capture_timeout=10)`; a `slmos>` reply means the shell is up.
   - **Jetson: confirm the image.** `serial_send(port_name=<sbc>, data="kernel status", capture_until="running kernel", capture_timeout=10)`: the `sha` must be the build's short sha (Step 1). The capture can stop at `running kernel` before the sha (Step 4's Embedded-Lab-Control#137 note); then follow with a short `serial_capture`. A different sha means the firmware booted another image: FAIL.
2. **On a timeout or panic,** report the last captured lines, mark the run FAIL, and go to Step 5. On Jetson, `L4TLauncher` or `login:` means the firmware skipped SLM-OS and booted SD Linux (see the deploy guide's Troubleshooting: `reloc: ABORT`, BootNext not set).
3. **Scan the capture for problems:**
   - errors: `[ERROR]`, `[FAIL]`, `panic`, `fault`, `exception`, `Synchronous`, `Unhandled Exception in EL3`;
   - warnings: `[WARN]`, `warning`.

   An `[ERROR]` line that is not on the list below makes the boot a FAIL, even when it reached `slmos>` (CLAUDE.md, "Reliability Testing"). Report the line, and file an issue if none covers it.

   Expected noise to ignore:
   - `[TELNETD] autostart: net_init failed` on Pi 5 without a network.

### Known `[ERROR]` lines

A boot that reaches `slmos>` may print these and still pass. Compare the message and the condition; file paths, line numbers and addresses differ by build. The same message under another condition is a new error. Every entry has an issue; take it off the list when the issue is fixed.

| `[ERROR]` line | Known only when | Issue |
|---|---|---|
| `pcie1: link training timeout after 100 ms (status=0x1e08f)` | pi-5-2, where no AI HAT+ answers (the log goes on with `hailo: no Hailo-8/8L endpoint on pcie1`). Not on a board with an AI HAT+ fitted | #1622 |
| `PHY auto-negotiate timed out — no link`, then `Failed to initialize network driver: cdns-macb` | pi-5-1, which has no Ethernet carrier | #1393 |
| `PMM: free of 4 pages at 0x... rejected: page 0x... is not allocated` | test kernel only, once, just before `[PASS] test_free_rejects_range_holding_a_free_page` | #1623 |
| `[slm] gguf parse: bad magic` | test kernel only, on the same line as `[PASS] test_load_rejects_non_gguf_bytes` or `[PASS] test_take_pages_caller_frees_on_failure` | #1623 |
| `[gguf] metadata arrays nested too deep, max levels =4`, `[gguf]   at file offset =85`, then `[slm] gguf parse: unknown meta type tag` | test kernel only, once each, before the stack inventory and `[PASS] test_load_rejects_deeply_nested_arrays` | #1623 |
| `[slm] gguf parse: bad magic`, then `slm load: failed to parse /boot/models/<name>.gguf` | test kernel only, on a board with a model under `/boot/models`, just before `[PASS] test_slm_load_is_zero_copy_and_unload_keeps_pages` | #1623 |
| `Failed to start DHCP client on eth0` | test kernel only, just before `[PASS] test_net_dhcp_start_failure_clears_pending_state` | #1623 |

### Known `[WARN]` lines

A `[WARN]` line never fails a boot by itself. The lines here look like a failure but are known, so they don't need a report. The list is not complete: normal boots print other `[WARN]` lines too, such as the notice that `/mnt/files` is a RAM disk on a Jetson.

| `[WARN]` line | Known only when | Issue |
|---|---|---|
| `xhci: ADDRESS_DEVICE(BSR=0) cc=4`, `usb_core: device_open failed`, `usb_core: hotplug enumerate failed rc=-1` | jetson-nano-1 and jetson-nano-2, once per boot to the shell, after `usb_core: hub has no connected downstream device` and `xhci: reusing already-enabled U0 PORTSC[5]`. The driver enumerates the onboard USB hub (`0bda:5489`, root port 6), finds nothing plugged into it, and then enumerates the same hub a second time, which fails. Seen since the USB network dongles were removed. On another root port, or with a device plugged into the hub, it is a new warning | #1852 |

## Step 4: Run shell commands

For each requested command:
```
serial_send(port_name=<sbc>, data="<cmd>", capture_until="slmos>", capture_timeout=<s>)
```

- **Always set `capture_until`** to a literal `slmos>`, not `&gt;`. Without it the call blocks for the whole timeout.
- For commands whose output ends with a known line (for example, a bench footer), match that line instead.
- **Until labctl's fixes for Embedded-Lab-Control#137 land:** the result header names the wrong pattern (`pattern 'None' matched`), and the capture can stop mid-line at the match. Trust that the capture matched, not the pattern name. When the rest of the matched line is needed (for example `kernel status`'s `running kernel:` line with its sha), follow with a short `serial_capture(port_name=<sbc>, timeout=5)` or match on a string that ends that line.
- **Garbled first characters** of the echoed command are a known cosmetic labctl issue. The command itself arrives intact; `Unknown command` means the build lacks it (for example `adduser` without `NET_SSHD=ON`).
- **On Jetson, output can slip to the next send.** Right after boot, the first command's output sometimes arrives with the following send (boot-time lines such as the DHCP messages interleave with it). If a reply is empty or belongs to the previous command, send it again.
- **Bench timeouts:** give `bench sched-policy` up to 90 s and set `capture_until` to its last line, `no winning policy`.

## Step 5: Leave the board functional, declare, release

These run on every path, including failures and early stops. Board policy: the board may stay changed if the task needs it, but it must be left functional, every change must be declared, and its power-on behaviour stated. By default the run still takes its test image off again (below), because a leftover session image, `.prev` backup or BootNext makes the next run's leftover checks stop and can change what a plain power-on boots.

**Take the test image off** unless `--keep` was given or the user asked to leave the new kernel installed:
- **Pi 5:** one `sdwire_update(sbc_name, 1, ..., reboot=false)` call (it powers the board off before switching the card).
  - For each name that existed before the deploy: rename `"<kernel>:<kernel>.test"` and `"<kernel>.prev:<kernel>"`, then delete `"<kernel>.test"`.
  - For each name the deploy created: delete `"<kernel>"`.

  Example with one existing name: `renames=["<kernel>:<kernel>.test", "<kernel>.prev:<kernel>"], deletes=["<kernel>.test"]`. Then, with the board still off, `sdwire_hash(sbc_name, 1, "<kernel>")` and the same for `config.txt`, for the fingerprint (and `sdwire_ls(sbc_name, 1)`: no `.prev` left).
- **Jetson (UEFI-direct):**
  1. Reach SD Linux (Step 2J.1). **If this run armed the jetson-nano-1 boot hook** (hook series) and has not disarmed it, a failed or stopped series included: power the board up as in 2J.1 unless SD Linux is already up, then run `scripts/jetson-uefi-loop.sh <ip> disarm` at once, in place of the ssh wait. It waits for ssh itself and cancels the hook inside its 15 s window. Otherwise, while its count is above 0, the hook reboots the board into the test image during this cleanup, and it stays installed after the release. If `disarm` gives up (`not reachable over SSH` after 240 s), follow "`disarm` gives up" under "Boot reliability mode".
  2. Undo the deploy, with the same flush and on-disk checks and no reboot:
     - after `--session` (with or without `--no-reboot`): `scripts/jetson-uefi-deploy.sh --session-clear <ip>` (deletes `SESSION.efi`, the "SLM-OS Session" entry, and a BootNext still pointing at it);
     - after a replacing deploy: `scripts/jetson-uefi-deploy.sh --restore <ip>` (renames `SLMOS.efi.prev` over `SLMOS.efi`; after `NO_ORIGINAL` deletes the new image and the marker). Exit 4, `NOTHING_TO_RESTORE`, means the deploy never got as far as the backup: compare `--check` with the before record instead.
  3. Record the **after** state: `scripts/jetson-uefi-deploy.sh --check <ip> <sha256 of SLMOS.efi from the before record>` (exits non-zero on a mismatch; it takes 16 to 64 hex digits, so the 16 the before `--check` printed are enough). If a BootNext shows up that was not in the before record (a deploy that set it and never rebooted), `--clear-bootnext <ip>`. Put the before and after `\EFI\SLMOS` listings and boot variables side by side in the report: any difference other than BootCurrent must be in the change log. The after output is the release fingerprint.

**With `--keep`:** the new kernel stays installed; declare it. Clear the backup, or the next run's leftover-backup check stops on it.
- **Pi 5:** `sdwire_update(sbc_name, 1, deletes=["<kernel>.prev", ...], reboot=false)`, listing each `.prev` the deploy made, then `sdwire_hash` the kept kernel. To keep the backups instead, declare them.
- **Jetson (UEFI-direct):** `--keep` uses the replacing deploy. From SD Linux, `scripts/jetson-uefi-deploy.sh --clear-prev <ip>` (deletes `SLMOS.efi.prev` and an `SLMOS.efi.none` marker); or leave the board at the SLM-OS shell and declare that `SLMOS.efi.prev` still needs clearing or restoring. The after `--check` then differs from the before record in `SLMOS.efi` only (and in the backup, if kept). On jetson-nano-2 the new image is now every user's power-on default; say so in `functional_state`.

**Power state.** The board ends in the power state the task specifies, or as found (Step 1b.1, and on a Jetson Step 1b.8) when the task doesn't say; state it in the release. On a Jetson leaving SD Linux, shut SD Linux down cleanly before any power cut (its rootfs is on the SD card):
- **off:** `ssh root@<ip> 'systemctl poweroff'`, wait for ping to stop (~20 s), then `power_off(sbc_name)`;
- **SLM-OS on jetson-nano-2:** `ssh root@<ip> 'systemctl poweroff'`, wait for ping to stop, then `power_off(sbc_name)`, at least 45 s, `power_on(sbc_name)` (never `power_cycle` after an OS poweroff, #1329), capture to `slmos>` (Step 3.1) and run `kernel status`: the sha is the image the board now boots by default, which goes in the fingerprint;
- **SD Linux:** leave it there.
- **jetson-nano-1 found running SLM-OS:** leave it at SD Linux, its power-on default, and say so in the release. The SLM-OS came from a one-shot BootNext, so a power cycle would not have brought it back either.
- **Found in an unknown state (either Jetson):** leave it on at its power-on default: SD Linux on jetson-nano-1, SLM-OS on jetson-nano-2 (the item above). Say in the release that the starting state was unknown.
- **Pi 5:** the board is off after the last `sdwire_hash`; `power_on(sbc_name)` if it should end on.

**Release on every path,** including failures and early stops, with a statement the next holder sees in its custody block:
```
release_sbc(sbc_name,
  summary="<what the run did; the change log: each change and whether it was reverted>",
  functional_state="<what a plain power-on does now, e.g. 'power_cycle boots UEFI-direct SLM-OS <sha> from SLMOS.efi (BootOrder 0009 first)', 'boots SD Linux (0002 falls through to 0001)', 'boots SLM-OS <sha> from kernel_2712.img'; and whether it is on or off now>",
  functional="yes" | "no" | "unknown",
  fingerprint={...})
```
- `functional="yes"` only when the board was seen booting what `functional_state` says, or its boot files and variables were checked to match a state already seen booting (the after `--check`, the `sdwire_hash`). `"no"` when the run knows it left the board broken (also tell the user). Otherwise `"unknown"`. On a Pi 5 the check is the `sdwire_hash` of each kernel left on the card: with `--keep`, equal to the build that reached `slmos>` in this run; after taking the test image off, equal to a hash on record (Step 1b.5's, or `last_fingerprint`) of a kernel already seen booting.
  - **A restored kernel counts as already seen booting** if its hash equals a fingerprint released with `functional: yes`, or this run saw that kernel at `slmos>`. With neither (a first claim with no earlier statement), boot it once: `power_on`, capture to `slmos>`, then `shutdown` and `power_off` if the board ends off. Or release `functional="unknown"` and say why.
  - This skill writes 16 hex digits of a sha256 in a fingerprint. That is its own convention (the Jetson deploy script prints 16), not a labctl rule, so compare the first 16 digits of an `sdwire_hash` digest with a recorded one.
- `fingerprint` (string keys and values, at most 32 keys and 2048 bytes as compact JSON; an invalid statement is refused with `invalid_release_statement` and nothing is released, so fix it and call again):
  - **Jetson:** what the after `--check` printed: `"SLMOS.efi sha256"` (16 hex), one key per other `\EFI\SLMOS` file (`"SLMOS.efi.prev"`, `"SESSION.efi"`: its sha, or `"absent"`), `"BootOrder"`, `"BootNext"` (`"unset"` if `--check` printed none), `"SLM-OS entries"` (for example `"Boot0009 SLM-OS Direct, Boot000E SLM-OS NVMe"`), `"BOOTAA64.efi"` (`"absent"` or its sha), and `"running"` (`kernel status` sha, `"SD Linux"` or `"off"`).
  - **Pi 5:** `"<kernel> sha256"` (the `sdwire_hash` digest, 16 hex) for each kernel name, `"config.txt sha256"`, `"autoboot.txt"` (`"present"`, `"disabled"` or `"absent"`), `".prev files"` (`"none"` or the list), `"partitions"` (from `sdwire_info`, for example `"p1 FAT32 SLMOS"`).

**Report:**
```
Deploy & Test: <sbc>  (<branch> @ <short sha>, rebased: yes/no)
-----------------------------------------------------------------
Build:   make kernel PLATFORM=<P> <flags> ... OK  (sha <16 hex>)
Deploy:  <Pi 5 sdwire | Jetson UEFI session | Jetson UEFI replace (backup)> ... OK
Boot:    'slmos>' after <N> s ... PASS | FAIL (<last lines>)  [Jetson: kernel status sha <short sha> | Pi 5: sdwire_hash matches the build]
Command: <cmd>
         <relevant output lines>
Errors:  <lines> | none
Board:   <test image removed, off | test image removed, back at SLM-OS <sha> | test image removed, at SD Linux | left on new kernel (--keep), <backup state>>
Changes: <the change log: each change, reverted or left>
State:   <Jetson: before/after --check listings and boot variables; differences = declared changes>
Custody: claim: activity <false | true: holders, actions, warning>; verified <how>; release: functional=<yes|no|unknown>, fingerprint <keys>
Power-on: <what a plain power-on boots now>
Power:   <only when measured: mean W, min/max W, energy J, window (server times), samples, coverage>
```
Post hardware results on the GitHub issue being worked on, if there is one.

## Measuring power

Boards on a metering plug (the lab's Kasa HS300 strip; the board's plug is in `lab://sbcs/<sbc>`, and a plug that can't meter returns the error `not_metering`) can be measured. `power_read(sbc_name)` returns the board's wall power now: `watts`, `volts`, `amps`, `outlet_on`, `measured_at` and `server_time` (labctl's clock). It is at the wall, so it includes the power supply's loss and runs higher than on-board rail sensors. Read `outlet_shared_with`: if another board shares the outlet, the reading includes it; say so.

To measure a run (a benchmark, an idle period, a boot):
1. **Start fast sampling:** `power_watch(sbc_name, minutes=<the run's length plus a margin>)`. labctl's monitor reads every metered outlet about every 5 s anyway; a watched one about 3 times a second. Watched outlets on one strip share its query budget, so watch only the board being measured, and stop it with `power_watch(sbc_name, minutes=0)` after the run.
2. **Bracket the workload with labctl's clock:** a `power_read` just before it starts and one just after it ends; their `server_time` values are the window. Don't use the agent's own clock.
3. **Query the window:** `power_samples(sbc_name, since=<server_time before>, until=<server_time after>)`. Both are labctl's clock (ISO-8601; without an offset, UTC), never the agent's. It returns `energy_joules` and `mean_watts` (over the covered time), `min_watts`, `max_watts`, `sample_count`, `coverage` (0-1: the share of the window whose readings are no more than 3 baseline intervals apart; below 1 there are gaps, listed in `gaps`, longest first) and `outlet_shared_with`. Asked right after the window ends, its end may not be covered yet: `readings_pending` and a note say how long to wait; wait and ask again. `include_samples=true` adds the readings (`{at, watts}`, averaged into `max_samples` buckets). A `warning` or the error `no_poller` means no power poller is running: report it, and fall back to `power_read` calls at a steady interval inside the window (a repeated `measured_at` is the same reading), energy as the trapezoid sum over `measured_at`. `power_read` and `power_watch` skip labctl's hardware lock, so they answer while a long `serial_send`, `serial_capture` or `boot_test` is in flight.
4. **Report:** mean W, min/max W, `energy_joules`, the window (server times), `sample_count`, `coverage` and the longest gap, and what the board was doing (for example "idle at `slmos>`", "`bench context` x3"). Never energy alone.

## Boot reliability mode (`--runs N`)

CLAUDE.md requires at least 10 cold boots for changes to boot, platform init, firmware, the timer, interrupts, the scheduler or SMP, and not for docs, host tools or runtime-only changes. Cold means a power-on boot of SLM-OS: a Pi 5 or jetson-nano-2 series counts, and so does a jetson-nano-1 series made with `--session --no-reboot` (#1539); the jetson-nano-1 hook series doesn't. `boot_test` takes at most 3 runs per call in this lab (labctl serializes calls across boards; see CLAUDE.md): repeat the call until N runs are done and sum the results. Until labctl's fixes for Embedded-Lab-Control#137 land, use `runs=1` per call and loop in this skill's own steps, or expect a multi-run call to outlive the MCP client's call limit and finish as a background task, and wait for it. Never start a second `boot_test` on a board while one is running. If any call's result starts with `Stopped:`, report the series as incomplete (runs done so far, and why), not as a pass rate.

**Each boot passes or fails by Step 3:** it reaches `slmos>` and prints no `[ERROR]` line other than the known ones. `boot_test` matches only the pattern, so give every call its own `output_dir="/var/lib/labctl/output/<task>-<sbc>-call<k>"` (labctl writes only under that directory) and scan each `run_<nn>.txt` in it before the next call. Until Embedded-Lab-Control#137 is fixed, `boot_test` writes a file only for a run that printed something: a run with no file printed nothing on the console. Take the run count from the tool's result, not from the files.

**The series stops at the first failed boot,** whichever run it is:
1. Make no further `boot_test` call. `boot_test` itself doesn't stop on a failure, so up to two more runs of the same call may have followed; don't count them.
2. Capture diagnostics before any power action: the failed run's output file or capture, what the console shows now (`serial_capture(port_name=<sbc>, timeout=20)` and an empty `serial_send`), and `power_read`. If `slmos>` answers, also `kernel status`.
3. Step 5, then report which boot failed and how. The series has failed. After a fix, run the whole series again from run 1.

A series that is incomplete or had a failed boot does not pass CLAUDE.md's hardware merge gate: don't merge, leave the PR open and report it.

- **Pi 5:** every power cycle boots the kernel on the card; these are cold boots.
  - **Once, before run 1:** the Step 2 deploy with the backup renames, `reboot=false` and the `sdwire_hash` check.
  - **Run 1 by hand:** `power_on`, then Step 3 (capture and the error scan).
  - **Remaining N-1 runs:**
    ```
    boot_test(sbc_name, expect_pattern="slmos>", runs=<≤3>, timeout=90, output_dir=<above>)
    ```
    Leave out `image` and `dest`: the kernel is already on the card, and passing them makes `boot_test` overwrite it with no backup. Scan each run's file after the call, and after the last call run `kernel status` (its `sha` must be the build's).
  - **Once, after the last run:** `shutdown` (hard rules), then Step 5.
- **jetson-nano-2:** every power cycle boots `SLMOS.efi`, so `boot_test` works directly; these are cold boots.
  - **Once, before run 1:** Steps 2J.1-2J.2, then `BOOT=none scripts/jetson-uefi-deploy.sh <ip> build/kernel/slmos.bin` (backup, flush, on-disk check; no reboot).
  - **Run 1 by hand:** `ssh root@<ip> 'systemctl poweroff'`, wait for ping to stop, then `power_off`, at least 45 s, `power_on` (never `power_cycle` after an OS poweroff, #1329), Step 3 (capture, `kernel status` sha check, scan). This proves the loop boots the new image.
  - **Remaining runs:** `boot_test(sbc_name, expect_pattern="slmos>", runs=<≤3>, timeout=120, output_dir=<above>)`, leaving out `image` and `dest`. Scan each run's file after the call, and after the last call run `kernel status` once more.
  - **Once, after the last run:** Step 5.
- **jetson-nano-1, cold series (counts, #1539):** a power-on reaches SD Linux, so each run starts there and sets BootNext with `--session --no-reboot`, then powers the board on cold. `boot_test` can't drive it (its power cycle would land in SD Linux), so every run is by hand. `--runs N` on jetson-nano-1 runs this series; the hook series below only when the user asks for it. BootOrder is not changed (ask the user before changing jetson-nano-1's BootOrder).
  - **Once, before run 1:** Steps 2J.1-2J.2. Change log: the first run's session file and entry, and each run's BootNext (revert `--session-clear <ip>`).
  - **Each run:** from SD Linux, `scripts/jetson-uefi-deploy.sh --session --no-reboot <ip> build/kernel/slmos.bin` (exit 0, ends `powering off`); wait for ping to stop; `power_read` (its `server_time` marks the start), `power_off`, wait at least 45 s, `power_read` again, `power_on`; Step 3 with `timeout=180` (`slmos>`, not SD Linux's `L4TLauncher` or `login:`; `kernel status` sha check; scan). Report the time off from the two `server_time` values. Then back to SD Linux: `power_cycle` from the running SLM-OS (or its `shutdown`, then `power_off`, at least 45 s, `power_on`), and wait for ssh. `--check <ip>` there shows the BootNext consumed (no `efi: BootNext` line) and BootOrder as in the before record.
  - **A failed run** ends the series ("The series stops at the first failed boot" above): capture diagnostics, then Step 5.
  - **Once, after the last run:** Step 5 (`--session-clear <ip>`, the after `--check`).
  - **On record:** two 3-boot series on 2026-12-17/18 (#1539, builds `9f8d184f` and `69a8255a`), 6 of 6: 57-61 s off, firmware `Boot-mode : Coldboot`, `slmos>` about 40 s after `power_on`, `kernel status` sha matched, no `[ERROR]` line; BootNext consumed and BootOrder unchanged after each, and the final `--check` identical to the before record (`docs/evidence/1539-no-reboot/`).
- **jetson-nano-1, hook series (warm, extra evidence only):** a power cycle reaches SD Linux, so every run boots SD Linux first and a boot hook on it sets BootNext and reboots (`scripts/jetson-uefi-loop.sh`, #1311). **These are warm reboots from Linux and don't count as cold boots** (#1541): the series doesn't meet CLAUDE.md's 10-cold-boot requirement, whatever its result; use the cold series above (or jetson-nano-2) for that. Run it only as extra evidence, and say in the report that the boots were warm. BootOrder is not changed (ask the user before changing jetson-nano-1's BootOrder).
  - **Once, before run 1:** Steps 2J.1-2J.2, then `scripts/jetson-uefi-deploy.sh --session <ip> build/kernel/slmos.bin` (boots run 1 by hand: Step 3 with the `kernel status` sha check). Then `power_cycle`, wait for ssh, and `ENTRY_LABEL="SLM-OS Session" scripts/jetson-uefi-loop.sh <ip> arm <N-1>`.
    The hook counts down and stops at 0, so N-1 covers run 2 and the N-2 `boot_test` runs exactly. `arm` refuses (`already armed; disarm first`) if an earlier run left a hook: run `disarm`, then `arm` again, and say so in the report. Add the armed hook to the change log (Step 1b.7; category `software`, revert `scripts/jetson-uefi-loop.sh <ip> disarm`).
  - **Run 2 by hand:** SD Linux is running after `arm`, and `boot_test` starts with a power cut, so shut it down first: `ssh root@<ip> 'systemctl poweroff'`, wait for ping to stop, then `power_off`, at least 45 s, `power_on` (never `power_cycle` after an OS poweroff, #1329). The board boots SD Linux, the hook reboots it, and SLM-OS comes up. Capture with `serial_capture(port_name=<sbc>, timeout=240, until_pattern="slmos>")`, not Step 3's pattern: that one stops at SD Linux's `L4TLauncher` or `login:`, which are expected here. Then the rest of Step 3 (`kernel status` sha check, scan from the SLM-OS banner on).
  - **Remaining N-2 runs:** `boot_test(sbc_name, expect_pattern="slmos>", runs=<≤2>, timeout=240, output_dir=<above>)`, leaving out `image` and `dest`; each starts from a running SLM-OS. Scan each run's file after the call, from the SLM-OS banner on. After the last call, `kernel status` once more.
  - **After a failed run** (run 2 or a `boot_test` run) the series is over; make no further `boot_test` call. Find out which OS is up before the cleanup: `scripts/jetson-uefi-loop.sh <ip> status` answers only from SD Linux, and tries ssh once (5 s) without waiting for a boot. It can also answer inside the hook's 15 s window, just before the hook reboots the board: if it prints `loop: ARMED, remaining=` with a number above 0, run `disarm` at once, before anything else.
    - **It answers (SD Linux is up):** go to Step 5 (its Jetson item 1 disarms the hook); don't cut SD Linux's power.
    - **It does not answer:** capture the console (`serial_capture`, `timeout=20`, `tail=40`) for the diagnostics, then go to Step 5.
    - **Remaining gap:** `boot_test` does not stop on a failure, so when a run leaves the board in SD Linux, the next run in the same call still cuts SD Linux's power. Hence `runs` of 2 or less here: a failure then costs at most one unclean cut per call (`runs=1`: none). Report any such cut. A stop-on-failure option in labctl's `boot_test` would close the gap (for the owner to file on Embedded-Lab-Control).
  - **What has been run on the board.** Recorded runs of run 2's clean shutdown, at least 45 s off and `power_on` are the D1 power add-on's cold boots on jetson-nano-1 (2026-12-15, PR #1542, `docs/evidence/d1-power/`): 5 of 5 counted SLM-OS boots reached `slmos>` after 47 to 60 s off. They booted the "SLM-OS Session" entry from a BootNext set by hand, before the deploy script could do it (`--session --no-reboot` does that step now, #1539), so the hook was not part of them. The hook itself passed 9/9 on 2026-12-02, at 125-128 s per run, in the older recipe that went from `arm` straight to `boot_test`. No run on record has the armed hook after a clean shutdown: say in the report how run 2 went.
  - **Once, after the last run:** `scripts/jetson-uefi-loop.sh <ip> disarm` (waits for ssh; `power_cycle` first if the board is at SLM-OS), then Step 5. After a full series the count is 0 and SD Linux stays up; after a shorter one, `disarm` cancels the hook in its 15 s window. `disarm` also clears a BootNext an interrupted run left; `status` shows the hook and boot variables.
  - **`disarm` gives up** (`not reachable over SSH`, exit 1, after 240 s): look at the console with `serial_capture(port_name=<sbc>, timeout=20, tail=40)` and an empty `serial_send`.
    - **SLM-OS is up:** the hook ran first. `power_cycle` and start `disarm` again at once. Each such pass lowers the count by one, and at 0 SD Linux stays up.
    - **SD Linux is up (`login:`) but ssh doesn't answer:** it is past the hook's window, so it stays up. Run `disarm` once more. If that fails too, don't cut SD Linux's power: tell the user and wait for their decision. If the run has to end first, release with `functional="unknown"` and name what is left: the boot hook, `SESSION.efi`, the "SLM-OS Session" entry, and their reverts (`disarm`, then `--session-clear <ip>`).
    - **Nothing on the console:** Step 1b.8's `power_read` check tells powered off from hung. Powered off: `power_off`, at least 45 s, `power_on`, then `disarm`. Hung: SD Linux may be what hung, so ask the user before cutting power.

Either way, report pass/fail with the failure pattern, for example "failed at boot 4 of 10, stalled after `[GA10B-P6]`". Then do Step 5.

## Networking smoke mode (`--net-smoke`, Jetson UEFI-direct)

Checks the onboard RJ45 (`eth0`, RTL8168) after a UEFI-direct boot. The lab Jetsons have no `usb0`: their USB network dongles were removed in December 2026. The checks: DHCP bound, ping, ARP (the reply comes from that NIC's MAC), TCP shell (port 2323), SSH (port 2222) and iperf3 (port 5201). The board-side steps go through labctl serial; the host half is `scripts/tests/jetson-uefi-net-smoke.sh`.

1. Build with `NET_SSHD=ON` (the default build has no SSH daemon and no `adduser`; pass `--no-ssh` to the script otherwise) and boot it (Steps 1-3; the session image keeps the board's default untouched).
2. `serial_send(port_name=<sbc>, data="ifconfig", capture_until="slmos>", capture_timeout=10)` until `eth0` shows `flags=UP,DHCP(bound)` (it binds a few seconds after the prompt). Save the reply to a scratchpad file.
3. Make a random password for this run, then `adduser root <pw>` (the reply must say `adduser root: ok`) and `iperf3d start`.
4. `scripts/tests/jetson-uefi-net-smoke.sh --ifconfig <file> --require eth0 --password <pw>` (set `IPERF3=` if iperf3 is not on PATH; without `--require eth0` the script also asks for `usb0` and fails, #1860). It prints one line per check and `net-smoke: PASS` or `net-smoke: FAIL (<n> checks failed)`. The SSH check logs in with the password and sends `net status` on stdin (SLM-OS's sshd starts its shell for an exec request too, so `ssh host <cmd>` does not run `<cmd>`).
5. On a failure, `net status` on the serial shell, and report it with the script's output.
6. Clean up: `iperf3d stop`. The user stays until the next boot: `deluser` refuses to remove the last user, and `/mnt/files` is RAM-backed on Jetson, so Step 5's power cycle or shutdown clears it.

Report the per-check lines and the iperf3 numbers in the Step 5 report.
